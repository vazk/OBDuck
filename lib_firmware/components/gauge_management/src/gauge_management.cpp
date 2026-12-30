#include "obduck/gauge_management/gauge_management.hpp"

#include "obduck/e2e_envelope/keys.hpp"

#include <cstring>

namespace obduck {
namespace gauge_management {
namespace {

using e2e_envelope::DetailCode;
using e2e_envelope::Outcome;
using e2e_envelope::Purpose;

constexpr std::size_t TRANSACTION_ID_BYTES = 16;
constexpr std::size_t PAIR_ROOT_BYTES = 32;

static_assert(obduck_admin_ManagementChallenge_size <= e2e_envelope::MAX_BODY_BYTES &&
                  obduck_admin_ManagementRequest_size <= e2e_envelope::MAX_BODY_BYTES &&
                  obduck_admin_ManagementResult_size <= e2e_envelope::MAX_BODY_BYTES,
              "every class 11 body fits the envelope's 512-byte bound");
static_assert(sizeof(obduck_admin_ManagementRequest_transaction_id_t::bytes) ==
                  TRANSACTION_ID_BYTES,
              "transaction_id is 16 bytes");
static_assert(sizeof(obduck_admin_InstallManagerPeer_hub_mac_t::bytes) == MAC_BYTES,
              "hub_mac is 6 bytes");

Outcome outcome_of(obduck_ctl_StatusCode status, DetailCode detail) {
    Outcome outcome;
    outcome.status = status;
    outcome.detail = detail;
    return outcome;
}

}  // namespace

const char MANAGEMENT_SALT_LABEL[] = "OBDuck/device-management/salt/v1";
const char MANAGEMENT_C2D_LABEL[] = "OBDuck/device-management/console-to-device/v1";
const char MANAGEMENT_D2C_LABEL[] = "OBDuck/device-management/device-to-console/v1";

void ManagementKeys::wipe() {
    crypto::secure_zero(console_to_device.data(), console_to_device.size());
    crypto::secure_zero(device_to_console.data(), device_to_console.size());
}

bool derive_management_keys(const RootKey& device_management_root, const Id& project_id,
                            const Id& device_id, ManagementKeys& keys_out) {
    e2e_envelope::KeyContext context;
    context.begin(MANAGEMENT_SALT_LABEL, project_id, device_id, device_management_root);
    const bool ok = context.expand(MANAGEMENT_C2D_LABEL, keys_out.console_to_device) &&
                    context.expand(MANAGEMENT_D2C_LABEL, keys_out.device_to_console);
    if (!ok) {
        keys_out.wipe();
    }
    return ok;
}

GaugeManagement::GaugeManagement(const Id& project_id, const Id& device_id,
                                 const ManagementKeys& keys, e2e_envelope::RandomSource& nonces,
                                 e2e_envelope::RandomSource& challenge_ids)
    : project_id_(project_id),
      device_id_(device_id),
      keys_(keys),
      nonces_(nonces),
      challenges_(challenge_ids) {
}

GaugeManagement::~GaugeManagement() {
    keys_.wipe();
    crypto::secure_zero(&state_, sizeof(state_));
    crypto::secure_zero(body_, sizeof(body_));
    crypto::secure_zero(&request_, sizeof(request_));
}

void GaugeManagement::set_state(const ManagementState& state) {
    state_ = state;
}

bool GaugeManagement::boot(const e2e_envelope::BootNonce& boot_nonce) {
    challenges_.clear();
    // An all-zero nonce is the failed draw it almost certainly is: no challenge may bind it.
    has_boot_nonce_ = !e2e_envelope::is_all_zero(boot_nonce.data(), boot_nonce.size());
    boot_nonce_ = has_boot_nonce_ ? boot_nonce : e2e_envelope::BootNonce();
    return has_boot_nonce_;
}

bool GaugeManagement::serves(uint8_t purpose, uint8_t kind) {
    return purpose == static_cast<uint8_t>(Purpose::MANAGEMENT) &&
           (kind == e2e_envelope::KIND_MANAGEMENT_CHALLENGE_REQUEST ||
            kind == e2e_envelope::KIND_MANAGEMENT_REQUEST);
}

void GaugeManagement::receive(const uint8_t* envelope, std::size_t length, uint64_t now_us,
                              e2e_envelope::Answer& answer_out) {
    answer_out.clear();
    counters_.envelopes = counters_.envelopes + 1;

    e2e_envelope::Header header;
    Outcome refusal;
    if (!e2e_envelope::check_before_open(envelope, length, project_id_, device_id_,
                                         &GaugeManagement::serves, header, refusal)) {
        counters_.refused_before_open = counters_.refused_before_open + 1;
        e2e_envelope::answer_plain(refusal, answer_out);
        return;
    }

    // Step 7 of the gate: this Gauge's Console -> device key, the only one it holds.
    std::size_t body_length = 0;
    if (!e2e_envelope::open(keys_.console_to_device, envelope, length, body_, body_length)) {
        counters_.refused_before_open = counters_.refused_before_open + 1;
        e2e_envelope::answer_plain(outcome_of(obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                                              DetailCode::ENVELOPE_AUTH_FAILED),
                                   answer_out);
        return;
    }

    if (header.kind == e2e_envelope::KIND_MANAGEMENT_CHALLENGE_REQUEST) {
        answer_challenge(now_us, answer_out);
    } else {
        answer_request(body_, body_length, now_us, answer_out);
    }
    crypto::secure_zero(body_, body_length);
    if (answer_out.kind == e2e_envelope::AnswerKind::NONE) {
        counters_.unanswered = counters_.unanswered + 1;
    }
}

void GaugeManagement::answer_challenge(uint64_t now_us, e2e_envelope::Answer& answer_out) {
    if (!has_boot_nonce_) {
        counters_.challenges_dropped = counters_.challenges_dropped + 1;
        return;
    }
    e2e_envelope::ChallengeId id = {};
    uint64_t expires_uptime_us = 0;
    if (challenges_.issue(now_us, id, expires_uptime_us) != e2e_envelope::IssueResult::ISSUED) {
        counters_.challenges_dropped = counters_.challenges_dropped + 1;
        return;
    }

    obduck_admin_ManagementChallenge& challenge = outgoing_.challenge;
    challenge = obduck_admin_ManagementChallenge_init_zero;
    challenge.challenge_id.size = static_cast<pb_size_t>(id.size());
    std::memcpy(challenge.challenge_id.bytes, id.data(), id.size());
    challenge.boot_nonce.size = static_cast<pb_size_t>(boot_nonce_.size());
    std::memcpy(challenge.boot_nonce.bytes, boot_nonce_.data(), boot_nonce_.size());
    challenge.project_revision = state_.active_revision;
    challenge.uptime_us = now_us;
    challenge.expires_uptime_us = expires_uptime_us;
    crypto::secure_zero(id.data(), id.size());

    if (e2e_envelope::seal_answer(keys_.device_to_console, Purpose::MANAGEMENT,
                                  e2e_envelope::KIND_MANAGEMENT_CHALLENGE, project_id_, device_id_,
                                  obduck_admin_ManagementChallenge_fields, &challenge, nonces_,
                                  scratch_, e2e_envelope::OUTCOME_OK, answer_out)) {
        counters_.challenges_issued = counters_.challenges_issued + 1;
    }
    crypto::secure_zero(&challenge, sizeof(challenge));
}

void GaugeManagement::answer_request(const uint8_t* body, std::size_t length, uint64_t now_us,
                                     e2e_envelope::Answer& answer_out) {
    request_ = obduck_admin_ManagementRequest_init_zero;
    if (!e2e_envelope::decode_body(obduck_admin_ManagementRequest_fields, body, length,
                                   &request_)) {
        // No challenge can be named, so none is consumed.
        result(nullptr,
               outcome_of(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                          DetailCode::MALFORMED_PAYLOAD),
               false, answer_out);
        return;
    }
    bool already_applied = false;
    const Outcome outcome = check_request(request_, now_us, already_applied);
    result(&request_, outcome, already_applied, answer_out);
    // The request carried a pair root: it does not outlive the answer.
    crypto::secure_zero(&request_, sizeof(request_));
}

Outcome GaugeManagement::check_request(const obduck_admin_ManagementRequest& request,
                                       uint64_t now_us, bool& already_applied_out) {
    already_applied_out = false;

    // 1 to 3. The challenge, consumed from its lookup on, its boot and its expiry.
    const Outcome redeemed =
        challenges_.redeem(request.challenge_id.bytes, request.challenge_id.size,
                           request.boot_nonce.bytes, request.boot_nonce.size, boot_nonce_, now_us);
    if (!redeemed.ok()) {
        return redeemed;
    }

    // 4. The transaction this Gauge last applied, at the revision it activated.
    if (state_.has_applied_transaction && request.transaction_id.size == TRANSACTION_ID_BYTES &&
        std::memcmp(request.transaction_id.bytes, state_.applied_transaction_id.data(),
                    TRANSACTION_ID_BYTES) == 0 &&
        request.next_revision == state_.active_revision) {
        already_applied_out = true;
        return e2e_envelope::OUTCOME_OK;
    }

    // 5. Revisions.
    if (request.current_revision != state_.active_revision) {
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE,
                          DetailCode::REVISION_CONFLICT);
    }
    if (request.next_revision <= request.current_revision) {
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE,
                          DetailCode::ROLLBACK_REVISION);
    }

    // 6. A partial configuration, and the one the Console composed the patch against.
    if (state_.has_manager_peer ||
        request.base_configuration_sha256.size != SHA256_BYTES ||
        std::memcmp(request.base_configuration_sha256.bytes, state_.configuration_sha256.data(),
                    SHA256_BYTES) != 0) {
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE,
                          DetailCode::BASE_CONFIGURATION_MISMATCH);
    }

    // 7. A transaction and an op, then the peer's content.
    if (request.transaction_id.size != TRANSACTION_ID_BYTES ||
        e2e_envelope::is_all_zero(request.transaction_id.bytes, TRANSACTION_ID_BYTES) ||
        request.which_op != obduck_admin_ManagementRequest_install_manager_peer_tag) {
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                          DetailCode::MALFORMED_PAYLOAD);
    }
    const obduck_admin_InstallManagerPeer& peer = request.op.install_manager_peer;
    const bool valid =
        peer.hub_device_id.size == e2e_envelope::ID_BYTES &&
        !e2e_envelope::is_all_zero(peer.hub_device_id.bytes, e2e_envelope::ID_BYTES) &&
        std::memcmp(peer.hub_device_id.bytes, device_id_.data(), e2e_envelope::ID_BYTES) != 0 &&
        peer.hub_mac.size == MAC_BYTES && !e2e_envelope::is_all_zero(peer.hub_mac.bytes, MAC_BYTES) &&
        (peer.hub_mac.bytes[0] & 0x01) == 0 && peer.hub_logical_address == HUB_LOGICAL_ADDRESS &&
        peer.a_to_c_pair_root.size == PAIR_ROOT_BYTES &&
        !e2e_envelope::is_all_zero(peer.a_to_c_pair_root.bytes, PAIR_ROOT_BYTES);
    if (!valid) {
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                          DetailCode::BUNDLE_CONTENT_INVALID);
    }

    // 8. The manager peer, active at next_revision, and the transaction that put it there.
    ManagerPeer installed;
    std::memcpy(installed.hub_device_id.data(), peer.hub_device_id.bytes, e2e_envelope::ID_BYTES);
    std::memcpy(installed.hub_mac.data(), peer.hub_mac.bytes, MAC_BYTES);
    installed.hub_logical_address = peer.hub_logical_address;
    std::memcpy(installed.a_to_c_pair_root.data(), peer.a_to_c_pair_root.bytes, PAIR_ROOT_BYTES);
    state_.manager_peer = installed;
    state_.has_manager_peer = true;
    state_.active_revision = request.next_revision;
    state_.has_applied_transaction = true;
    std::memcpy(state_.applied_transaction_id.data(), request.transaction_id.bytes,
                TRANSACTION_ID_BYTES);
    crypto::secure_zero(installed.a_to_c_pair_root.data(), installed.a_to_c_pair_root.size());
    counters_.peers_installed = counters_.peers_installed + 1;
    return e2e_envelope::OUTCOME_OK;
}

void GaugeManagement::result(const obduck_admin_ManagementRequest* request,
                             const Outcome& outcome, bool already_applied,
                             e2e_envelope::Answer& answer_out) {
    obduck_admin_ManagementResult& message = outgoing_.result;
    message = obduck_admin_ManagementResult_init_zero;
    if (request != nullptr) {
        message.challenge_id.size = request->challenge_id.size;
        std::memcpy(message.challenge_id.bytes, request->challenge_id.bytes,
                    request->challenge_id.size);
        message.transaction_id.size = request->transaction_id.size;
        std::memcpy(message.transaction_id.bytes, request->transaction_id.bytes,
                    request->transaction_id.size);
    }
    message.status = outcome.status;
    message.detail_code = static_cast<uint32_t>(outcome.detail);
    message.project_revision = state_.active_revision;
    // OK only (D-098): every OK carries detail NONE, and this says what kind of OK it was.
    message.already_applied = outcome.ok() && already_applied;

    if (e2e_envelope::seal_answer(keys_.device_to_console, Purpose::MANAGEMENT,
                                  e2e_envelope::KIND_MANAGEMENT_RESULT, project_id_, device_id_,
                                  obduck_admin_ManagementResult_fields, &message, nonces_, scratch_,
                                  outcome, answer_out)) {
        counters_.results = counters_.results + 1;
    }
}

}  // namespace gauge_management
}  // namespace obduck
