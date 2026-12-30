#include "obduck/hub_admin/hub_admin.hpp"

#include "obduck/e2e_envelope/keys.hpp"

#include <cstring>

namespace obduck {
namespace hub_admin {
namespace {

using e2e_envelope::DetailCode;
using e2e_envelope::Outcome;
using e2e_envelope::Purpose;

constexpr std::size_t TRANSACTION_ID_BYTES = 16;
constexpr std::size_t PAIR_ROOT_BYTES = 32;
constexpr std::size_t SHA256_BYTES = 32;

static_assert(obduck_admin_AdminChallenge_size <= e2e_envelope::MAX_BODY_BYTES &&
                  obduck_admin_RosterRequest_size <= e2e_envelope::MAX_BODY_BYTES &&
                  obduck_admin_RosterResult_size <= e2e_envelope::MAX_BODY_BYTES &&
                  obduck_admin_RuntimeCommand_size <= e2e_envelope::MAX_BODY_BYTES &&
                  obduck_admin_RuntimeResult_size <= e2e_envelope::MAX_BODY_BYTES,
              "every class 10 body fits the envelope's 512-byte bound");
static_assert(sizeof(obduck_admin_RosterRequest_transaction_id_t::bytes) == TRANSACTION_ID_BYTES,
              "transaction_id is 16 bytes");
static_assert(sizeof(obduck_admin_StageMember_factory_mac_t::bytes) == MAC_BYTES,
              "factory_mac is 6 bytes");
static_assert(boot_identity::BOOT_NONCE_BYTES == e2e_envelope::BOOT_NONCE_BYTES,
              "one boot nonce");

Outcome outcome_of(obduck_ctl_StatusCode status, DetailCode detail) {
    Outcome outcome;
    outcome.status = status;
    outcome.detail = detail;
    return outcome;
}

bool bytes_equal(const pb_size_t left_size, const uint8_t* left, const pb_size_t right_size,
                 const uint8_t* right) {
    return left_size == right_size && std::memcmp(left, right, left_size) == 0;
}

bool same_member(const obduck_admin_StageMember& left, const obduck_admin_StageMember& right) {
    return bytes_equal(left.device_id.size, left.device_id.bytes, right.device_id.size,
                       right.device_id.bytes) &&
           bytes_equal(left.factory_mac.size, left.factory_mac.bytes, right.factory_mac.size,
                       right.factory_mac.bytes) &&
           left.role == right.role &&
           bytes_equal(left.pair_root.size, left.pair_root.bytes, right.pair_root.size,
                       right.pair_root.bytes) &&
           left.logical_address == right.logical_address &&
           bytes_equal(left.configuration_sha256.size, left.configuration_sha256.bytes,
                       right.configuration_sha256.size, right.configuration_sha256.bytes);
}

// A recorded runtime result is its CommandResult's encoding, which fits the cache's 32 bytes:
// four varints of at most five bytes and their tags.
bool pack_result(const obduck_ctl_CommandResult& result, boot_identity::CommandResult& packed) {
    packed = boot_identity::CommandResult();
    std::size_t length = 0;
    if (!e2e_envelope::encode_body(obduck_ctl_CommandResult_fields, &result, packed.bytes.data(),
                                   packed.bytes.size(), length)) {
        return false;
    }
    packed.length = length;
    return true;
}

bool unpack_result(const boot_identity::CommandResult& packed, obduck_ctl_CommandResult& result) {
    result = obduck_ctl_CommandResult_init_zero;
    return e2e_envelope::decode_body(obduck_ctl_CommandResult_fields, packed.bytes.data(),
                                     packed.length, &result);
}

}  // namespace

const char ADMIN_SALT_LABEL[] = "OBDuck/project-admin/salt/v1";
const char ROSTER_C2H_LABEL[] = "OBDuck/project-admin/roster/console-to-hub/v1";
const char ROSTER_H2C_LABEL[] = "OBDuck/project-admin/roster/hub-to-console/v1";
const char RUNTIME_C2H_LABEL[] = "OBDuck/project-admin/runtime/console-to-hub/v1";
const char RUNTIME_H2C_LABEL[] = "OBDuck/project-admin/runtime/hub-to-console/v1";

void AdminKeys::wipe() {
    crypto::secure_zero(roster_c2h.data(), roster_c2h.size());
    crypto::secure_zero(roster_h2c.data(), roster_h2c.size());
    crypto::secure_zero(runtime_c2h.data(), runtime_c2h.size());
    crypto::secure_zero(runtime_h2c.data(), runtime_h2c.size());
}

bool derive_admin_keys(const RootKey& project_admin_key, const Id& project_id, const Id& hub_id,
                       AdminKeys& keys_out) {
    e2e_envelope::KeyContext context;
    context.begin(ADMIN_SALT_LABEL, project_id, hub_id, project_admin_key);
    const bool ok = context.expand(ROSTER_C2H_LABEL, keys_out.roster_c2h) &&
                    context.expand(ROSTER_H2C_LABEL, keys_out.roster_h2c) &&
                    context.expand(RUNTIME_C2H_LABEL, keys_out.runtime_c2h) &&
                    context.expand(RUNTIME_H2C_LABEL, keys_out.runtime_h2c);
    if (!ok) {
        keys_out.wipe();
    }
    return ok;
}

HubAdmin::HubAdmin(const Id& project_id, const Id& hub_id, const AdminKeys& keys,
                   RuntimeDomain& runtime, e2e_envelope::RandomSource& nonces,
                   e2e_envelope::RandomSource& challenge_ids)
    : project_id_(project_id),
      hub_id_(hub_id),
      keys_(keys),
      runtime_(runtime),
      nonces_(nonces),
      challenges_(challenge_ids) {
}

HubAdmin::~HubAdmin() {
    keys_.wipe();
    crypto::secure_zero(&pending_, sizeof(pending_));
    crypto::secure_zero(body_, sizeof(body_));
    crypto::secure_zero(&incoming_, sizeof(incoming_));
}

bool HubAdmin::set_roster(uint32_t active_revision, const RosterMember* members,
                          std::size_t count) {
    if (count > MAX_ACTIVE_MEMBERS || (members == nullptr && count != 0)) {
        return false;
    }
    active_revision_ = active_revision;
    for (std::size_t index = 0; index < count; index = index + 1) {
        members_[index] = members[index];
    }
    member_count_ = count;
    return true;
}

bool HubAdmin::boot(const e2e_envelope::BootNonce& boot_nonce) {
    challenges_.clear();
    crypto::secure_zero(&pending_, sizeof(pending_));
    pending_ = PendingRecord();
    // CommandTarget clears its result cache, and refuses an all-zero nonce.
    return command_target_.begin_boot(boot_nonce);
}

bool HubAdmin::serves(uint8_t purpose, uint8_t kind) {
    if (purpose == static_cast<uint8_t>(Purpose::ROSTER)) {
        return kind == e2e_envelope::KIND_ADMIN_CHALLENGE_REQUEST ||
               kind == e2e_envelope::KIND_ROSTER_REQUEST;
    }
    if (purpose == static_cast<uint8_t>(Purpose::RUNTIME)) {
        return kind == e2e_envelope::KIND_RUNTIME_COMMAND;
    }
    return false;
}

void HubAdmin::receive(const uint8_t* envelope, std::size_t length, uint64_t now_us,
                       e2e_envelope::Answer& answer_out) {
    answer_out.clear();
    counters_.envelopes = counters_.envelopes + 1;

    e2e_envelope::Header header;
    Outcome refusal;
    if (!e2e_envelope::check_before_open(envelope, length, project_id_, hub_id_, &HubAdmin::serves,
                                         header, refusal)) {
        counters_.refused_before_open = counters_.refused_before_open + 1;
        e2e_envelope::answer_plain(refusal, answer_out);
        return;
    }

    // Step 7: the one key the purpose and direction name.
    const bool roster = header.purpose == static_cast<uint8_t>(Purpose::ROSTER);
    const crypto::AeadKey& key = roster ? keys_.roster_c2h : keys_.runtime_c2h;
    std::size_t body_length = 0;
    if (!e2e_envelope::open(key, envelope, length, body_, body_length)) {
        counters_.refused_before_open = counters_.refused_before_open + 1;
        e2e_envelope::answer_plain(outcome_of(obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                                              DetailCode::ENVELOPE_AUTH_FAILED),
                                   answer_out);
        return;
    }

    if (!roster) {
        answer_runtime(body_, body_length, now_us, answer_out);
    } else if (header.kind == e2e_envelope::KIND_ADMIN_CHALLENGE_REQUEST) {
        // The body is AdminChallengeRequest {}: anything in it is a field this build does not
        // know, which a receiver skips.
        answer_challenge(now_us, answer_out);
    } else {
        answer_roster(body_, body_length, now_us, answer_out);
    }
    crypto::secure_zero(body_, body_length);
    if (answer_out.kind == e2e_envelope::AnswerKind::NONE) {
        counters_.unanswered = counters_.unanswered + 1;
    }
}

void HubAdmin::answer_challenge(uint64_t now_us, e2e_envelope::Answer& answer_out) {
    // A Hub with no boot identity has no boot to bind a challenge to.
    if (!command_target_.has_identity()) {
        counters_.challenges_dropped = counters_.challenges_dropped + 1;
        return;
    }
    e2e_envelope::ChallengeId id = {};
    uint64_t expires_uptime_us = 0;
    if (challenges_.issue(now_us, id, expires_uptime_us) != e2e_envelope::IssueResult::ISSUED) {
        // Dropped: past four in one second, or no random ID to give.
        counters_.challenges_dropped = counters_.challenges_dropped + 1;
        return;
    }

    obduck_admin_AdminChallenge& challenge = outgoing_.challenge;
    challenge = obduck_admin_AdminChallenge_init_zero;
    challenge.challenge_id.size = static_cast<pb_size_t>(id.size());
    std::memcpy(challenge.challenge_id.bytes, id.data(), id.size());
    challenge.boot_nonce.size = boot_identity::BOOT_NONCE_BYTES;
    std::memcpy(challenge.boot_nonce.bytes, command_target_.boot_nonce().data(),
                boot_identity::BOOT_NONCE_BYTES);
    challenge.project_revision = active_revision_;
    challenge.uptime_us = now_us;
    challenge.expires_uptime_us = expires_uptime_us;
    crypto::secure_zero(id.data(), id.size());

    if (e2e_envelope::seal_answer(keys_.roster_h2c, Purpose::ROSTER,
                                  e2e_envelope::KIND_ADMIN_CHALLENGE, project_id_, hub_id_,
                                  obduck_admin_AdminChallenge_fields, &challenge, nonces_,
                                  scratch_, e2e_envelope::OUTCOME_OK, answer_out)) {
        counters_.challenges_issued = counters_.challenges_issued + 1;
    }
    crypto::secure_zero(&challenge, sizeof(challenge));
}

// ---------------------------------------------------------------------------------------------
// Roster
// ---------------------------------------------------------------------------------------------

void HubAdmin::answer_roster(const uint8_t* body, std::size_t length, uint64_t now_us,
                             e2e_envelope::Answer& answer_out) {
    obduck_admin_RosterRequest& request = incoming_.roster;
    request = obduck_admin_RosterRequest_init_zero;
    if (!e2e_envelope::decode_body(obduck_admin_RosterRequest_fields, body, length, &request)) {
        // No challenge can be named, so none is consumed.
        roster_result(nullptr,
                      outcome_of(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                                 DetailCode::MALFORMED_PAYLOAD),
                      false, answer_out);
        return;
    }
    bool already_applied = false;
    const Outcome outcome = check_roster(request, now_us, already_applied);
    roster_result(&request, outcome, already_applied, answer_out);
    crypto::secure_zero(&request, sizeof(request));
}

Outcome HubAdmin::check_roster(const obduck_admin_RosterRequest& request, uint64_t now_us,
                               bool& already_applied_out) {
    already_applied_out = false;

    // 1 to 3. The challenge, consumed from its lookup on, its boot and its expiry.
    const Outcome redeemed = challenges_.redeem(
        request.challenge_id.bytes, request.challenge_id.size, request.boot_nonce.bytes,
        request.boot_nonce.size, command_target_.boot_nonce(), now_us);
    if (!redeemed.ok()) {
        return redeemed;
    }

    // 4. Revisions. Conflicting revisions fail visibly, never merged.
    if (request.current_revision != active_revision_) {
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE,
                          DetailCode::REVISION_CONFLICT);
    }
    if (request.next_revision <= request.current_revision) {
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE,
                          DetailCode::ROLLBACK_REVISION);
    }

    // 5. The pending record's expiry, on this boot's uptime.
    if (request.expires_uptime_us <= now_us) {
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                          DetailCode::DEADLINE_EXPIRED);
    }
    if (request.expires_uptime_us - now_us > ROSTER_EXPIRY_MAX_US) {
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                          DetailCode::DEADLINE_TOO_FAR);
    }

    // 6. A transaction and an op. An op number this build does not know is skipped by the
    //    decoder and leaves the oneof unset, so it lands here.
    if (request.transaction_id.size != TRANSACTION_ID_BYTES ||
        e2e_envelope::is_all_zero(request.transaction_id.bytes, TRANSACTION_ID_BYTES) ||
        request.which_op == 0) {
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                          DetailCode::MALFORMED_PAYLOAD);
    }

    const bool pending_is_this_transaction =
        pending_.present && std::memcmp(pending_.transaction_id.data(),
                                        request.transaction_id.bytes, TRANSACTION_ID_BYTES) == 0;

    // 7. AbortTransaction.
    if (request.which_op == obduck_admin_RosterRequest_abort_transaction_tag) {
        if (pending_is_this_transaction) {
            crypto::secure_zero(&pending_, sizeof(pending_));
            pending_ = PendingRecord();
            return e2e_envelope::OUTCOME_OK;
        }
        already_applied_out = true;
        return e2e_envelope::OUTCOME_OK;
    }

    // 8. This transaction already pending.
    if (pending_is_this_transaction) {
        if (pending_has_same_content(request)) {
            pending_.expires_uptime_us = request.expires_uptime_us;
            already_applied_out = true;
            return e2e_envelope::OUTCOME_OK;
        }
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                          DetailCode::TRANSACTION_CONFLICT);
    }

    // 9. StageMember's content. The only other op is AbortTransaction, handled above.
    if (request.which_op != obduck_admin_RosterRequest_stage_member_tag) {
        return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                          DetailCode::MALFORMED_PAYLOAD);
    }
    const Outcome content = check_stage_member(request.op.stage_member);
    if (!content.ok()) {
        return content;
    }

    // 10. The pending record, replacing one of another transaction without asking (D-088).
    crypto::secure_zero(&pending_, sizeof(pending_));
    pending_ = PendingRecord();
    pending_.present = true;
    std::memcpy(pending_.transaction_id.data(), request.transaction_id.bytes, TRANSACTION_ID_BYTES);
    pending_.current_revision = request.current_revision;
    pending_.next_revision = request.next_revision;
    pending_.expires_uptime_us = request.expires_uptime_us;
    pending_.member = request.op.stage_member;
    return e2e_envelope::OUTCOME_OK;
}

bool HubAdmin::pending_has_same_content(const obduck_admin_RosterRequest& request) const {
    return request.current_revision == pending_.current_revision &&
           request.next_revision == pending_.next_revision &&
           request.which_op == obduck_admin_RosterRequest_stage_member_tag &&
           same_member(request.op.stage_member, pending_.member);
}

Outcome HubAdmin::check_stage_member(const obduck_admin_StageMember& member) const {
    const Outcome invalid = outcome_of(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                                       DetailCode::BUNDLE_CONTENT_INVALID);
    // A nonzero 16-byte ID that is not the Hub's own.
    if (member.device_id.size != e2e_envelope::ID_BYTES ||
        e2e_envelope::is_all_zero(member.device_id.bytes, e2e_envelope::ID_BYTES) ||
        std::memcmp(member.device_id.bytes, hub_id_.data(), e2e_envelope::ID_BYTES) == 0) {
        return invalid;
    }
    // A unicast, nonzero MAC: the multicast bit is bit 0 of the first byte.
    if (member.factory_mac.size != MAC_BYTES ||
        e2e_envelope::is_all_zero(member.factory_mac.bytes, MAC_BYTES) ||
        (member.factory_mac.bytes[0] & 0x01) != 0) {
        return invalid;
    }
    if (member.role != obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE) {
        return invalid;
    }
    if (member.pair_root.size != PAIR_ROOT_BYTES ||
        e2e_envelope::is_all_zero(member.pair_root.bytes, PAIR_ROOT_BYTES)) {
        return invalid;
    }
    if (member.logical_address < GAUGE_ADDRESS_FIRST ||
        member.logical_address > GAUGE_ADDRESS_LAST) {
        return invalid;
    }
    if (member.configuration_sha256.size != SHA256_BYTES) {
        return invalid;
    }

    for (std::size_t index = 0; index < member_count_; index = index + 1) {
        const RosterMember& active = members_[index];
        if (std::memcmp(active.device_id.data(), member.device_id.bytes, e2e_envelope::ID_BYTES) ==
                0 ||
            std::memcmp(active.factory_mac.data(), member.factory_mac.bytes, MAC_BYTES) == 0 ||
            active.logical_address == member.logical_address) {
            return outcome_of(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                              DetailCode::MEMBER_CONFLICT);
        }
    }
    return e2e_envelope::OUTCOME_OK;
}

void HubAdmin::roster_result(const obduck_admin_RosterRequest* request, const Outcome& outcome,
                             bool already_applied, e2e_envelope::Answer& answer_out) {
    obduck_admin_RosterResult& result = outgoing_.roster;
    result = obduck_admin_RosterResult_init_zero;
    if (request != nullptr) {
        result.challenge_id.size = request->challenge_id.size;
        std::memcpy(result.challenge_id.bytes, request->challenge_id.bytes,
                    request->challenge_id.size);
        result.transaction_id.size = request->transaction_id.size;
        std::memcpy(result.transaction_id.bytes, request->transaction_id.bytes,
                    request->transaction_id.size);
    }
    result.status = outcome.status;
    result.detail_code = static_cast<uint32_t>(outcome.detail);
    result.project_revision = active_revision_;
    result.pending_revision = pending_.present ? pending_.next_revision : 0;
    // OK only (D-098): every OK carries detail NONE, and this says what kind of OK it was.
    result.already_applied = outcome.ok() && already_applied;

    if (e2e_envelope::seal_answer(keys_.roster_h2c, Purpose::ROSTER,
                                  e2e_envelope::KIND_ROSTER_RESULT, project_id_, hub_id_,
                                  obduck_admin_RosterResult_fields, &result, nonces_, scratch_,
                                  outcome, answer_out)) {
        counters_.roster_results = counters_.roster_results + 1;
    }
}

// ---------------------------------------------------------------------------------------------
// Runtime
// ---------------------------------------------------------------------------------------------

void HubAdmin::answer_runtime(const uint8_t* body, std::size_t length, uint64_t now_us,
                              e2e_envelope::Answer& answer_out) {
    obduck_admin_RuntimeCommand& command = incoming_.runtime;
    command = obduck_admin_RuntimeCommand_init_zero;
    if (!e2e_envelope::decode_body(obduck_admin_RuntimeCommand_fields, body, length, &command)) {
        runtime_refusal(0, obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                        DetailCode::MALFORMED_PAYLOAD, answer_out);
        return;
    }
    // An absent request decodes as an empty one, and its empty sender is refused first.
    const obduck_ctl_CommandRequest& request = command.request;
    const uint32_t request_id = request.request_id;

    // 1. The Console's identity, which scopes the result cache.
    if (request.sender_id.size != boot_identity::SENDER_ID_BYTES ||
        e2e_envelope::is_all_zero(request.sender_id.bytes, boot_identity::SENDER_ID_BYTES)) {
        runtime_refusal(request_id, obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                        DetailCode::INVALID_IDENTIFIER, answer_out);
        return;
    }

    // 2. A command, a request ID, and a boot nonce of the right length. A command number from
    //    a newer schema is skipped by the decoder and leaves the oneof unset.
    if (request.which_command == 0) {
        runtime_refusal(request_id, obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED,
                        DetailCode::UNKNOWN_MESSAGE_TYPE, answer_out);
        return;
    }
    if (request_id == 0) {
        runtime_refusal(0, obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                        DetailCode::MALFORMED_PAYLOAD, answer_out);
        return;
    }
    // Never padded: a short nonce in a zeroed array would be the GetStatus wildcard.
    if (request.boot_nonce.size != boot_identity::BOOT_NONCE_BYTES) {
        runtime_refusal(request_id, obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                        DetailCode::INVALID_IDENTIFIER, answer_out);
        return;
    }

    // 3. This boot, or the zero wildcard for GetStatus only (D-045). A Hub with no boot
    //    identity has no boot to name, and answers as ctl_dispatch does.
    if (!command_target_.has_identity()) {
        runtime_refusal(request_id, obduck_ctl_StatusCode_STATUS_CODE_INTERNAL_ERROR,
                        DetailCode::NONE, answer_out);
        return;
    }
    boot_identity::SenderId sender_id = {};
    std::memcpy(sender_id.data(), request.sender_id.bytes, sender_id.size());
    boot_identity::BootNonce boot_nonce = {};
    std::memcpy(boot_nonce.data(), request.boot_nonce.bytes, boot_nonce.size());

    const bool get_status = request.which_command == obduck_ctl_CommandRequest_get_status_tag;
    const bool current = crypto::constant_time_equal(
        boot_nonce.data(), command_target_.boot_nonce().data(), boot_identity::BOOT_NONCE_BYTES);
    if (!current && !(get_status && boot_identity::is_zero_boot_nonce(boot_nonce))) {
        runtime_refusal(request_id, obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE,
                        DetailCode::NONE, answer_out);
        return;
    }

    // 4. GetStatus: now, with the report; neither deadline-checked nor recorded.
    if (get_status) {
        obduck_ctl_StatusReport& report = outgoing_.runtime.status;
        report = obduck_ctl_StatusReport_init_zero;
        runtime_.fill_status(report);
        report.project_id.size = e2e_envelope::ID_BYTES;
        std::memcpy(report.project_id.bytes, project_id_.data(), e2e_envelope::ID_BYTES);
        report.hub_device_id.size = e2e_envelope::ID_BYTES;
        std::memcpy(report.hub_device_id.bytes, hub_id_.data(), e2e_envelope::ID_BYTES);
        report.project_revision = active_revision_;
        report.state_revision = runtime_.state_revision();
        report.boot_nonce.size = boot_identity::BOOT_NONCE_BYTES;
        std::memcpy(report.boot_nonce.bytes, command_target_.boot_nonce().data(),
                    boot_identity::BOOT_NONCE_BYTES);
        report.uptime_us = now_us;
        runtime_result(request_id, obduck_ctl_StatusCode_STATUS_CODE_OK, 0,
                       runtime_.state_revision(), &report, answer_out);
        return;
    }

    // 4. GetLogStatus: a read, answered now by the domain; neither deadline-checked nor
    // recorded, and before the state and project revisions (D-112). Step 3 held it to this boot.
    if (request.which_command == obduck_ctl_CommandRequest_get_log_status_tag) {
        const RuntimeOutcome outcome = runtime_.execute(request);
        const uint32_t state_revision =
            outcome.status == obduck_ctl_StatusCode_STATUS_CODE_OK ? runtime_.state_revision() : 0;
        runtime_result(request_id, outcome.status, outcome.detail_code, state_revision, nullptr,
                       answer_out);
        return;
    }

    // 5. The deadline, on this boot's uptime: good up to and including it.
    if (now_us > command.deadline_uptime_us) {
        runtime_refusal(request_id, obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE,
                        DetailCode::DEADLINE_EXPIRED, answer_out);
        return;
    }
    if (command.deadline_uptime_us - now_us > RUNTIME_DEADLINE_MAX_US) {
        runtime_refusal(request_id, obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                        DetailCode::DEADLINE_TOO_FAR, answer_out);
        return;
    }

    // 6. The result cache. CommandTarget checks the nonce again, which step 3 passed.
    boot_identity::CommandResult recorded;
    const boot_identity::CommandVerdict verdict = command_target_.evaluate(
        boot_identity::CommandClass::STATE_CHANGING, sender_id, boot_nonce, request_id, recorded);
    if (verdict == boot_identity::CommandVerdict::ACCEPT_CACHED_RESULT) {
        obduck_ctl_CommandResult result;
        if (!unpack_result(recorded, result)) {
            runtime_refusal(request_id, obduck_ctl_StatusCode_STATUS_CODE_INTERNAL_ERROR,
                            DetailCode::NONE, answer_out);
            return;
        }
        counters_.runtime_replays = counters_.runtime_replays + 1;
        runtime_result(result.request_id, result.status, result.detail_code,
                       result.state_revision, nullptr, answer_out);
        return;
    }
    if (verdict != boot_identity::CommandVerdict::ACCEPT_AND_EXECUTE) {
        // Accepted only by name: a verdict this code does not list is refused, not run.
        runtime_refusal(request_id, obduck_ctl_StatusCode_STATUS_CODE_INTERNAL_ERROR,
                        DetailCode::NONE, answer_out);
        return;
    }

    // 7. The state the command was composed against, after the cache.
    if (command.expected_state_revision != runtime_.state_revision()) {
        runtime_refusal(request_id, obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE,
                        DetailCode::STATE_REVISION_MISMATCH, answer_out);
        return;
    }

    // 8. The project revision, then execution, recorded.
    if (request.project_revision != active_revision_) {
        runtime_refusal(request_id, obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE,
                        DetailCode::NONE, answer_out);
        return;
    }
    const RuntimeOutcome outcome = runtime_.execute(request);
    obduck_ctl_CommandResult result = obduck_ctl_CommandResult_init_zero;
    result.request_id = request_id;
    result.status = outcome.status;
    result.detail_code = outcome.detail_code;
    result.state_revision =
        outcome.status == obduck_ctl_StatusCode_STATUS_CODE_OK ? runtime_.state_revision() : 0;
    boot_identity::CommandResult packed;
    if (pack_result(result, packed)) {
        command_target_.record_result(boot_identity::CommandClass::STATE_CHANGING, sender_id,
                                      request_id, packed);
    }
    runtime_result(result.request_id, result.status, result.detail_code, result.state_revision,
                   nullptr, answer_out);
}

void HubAdmin::runtime_refusal(uint32_t request_id, obduck_ctl_StatusCode status,
                               DetailCode detail, e2e_envelope::Answer& answer_out) {
    // A refusal reports no state (D-083).
    runtime_result(request_id, status, static_cast<uint32_t>(detail), 0, nullptr, answer_out);
}

void HubAdmin::runtime_result(uint32_t request_id, obduck_ctl_StatusCode status,
                              uint32_t detail_code, uint32_t state_revision,
                              const obduck_ctl_StatusReport* report,
                              e2e_envelope::Answer& answer_out) {
    obduck_admin_RuntimeResult& message = outgoing_.runtime;
    // The report, when there is one, is already in place: it is this message's own field.
    message.has_result = true;
    message.result = obduck_ctl_CommandResult_init_zero;
    message.result.request_id = request_id;
    message.result.status = status;
    message.result.detail_code = detail_code;
    message.result.state_revision = state_revision;
    message.has_status = report != nullptr;
    if (report == nullptr) {
        message.status = obduck_ctl_StatusReport_init_zero;
    }

    Outcome outcome;
    outcome.status = status;
    outcome.detail = static_cast<DetailCode>(detail_code);
    if (e2e_envelope::seal_answer(keys_.runtime_h2c, Purpose::RUNTIME,
                                  e2e_envelope::KIND_RUNTIME_RESULT, project_id_, hub_id_,
                                  obduck_admin_RuntimeResult_fields, &message, nonces_, scratch_,
                                  outcome, answer_out)) {
        counters_.runtime_results = counters_.runtime_results + 1;
    }
}

}  // namespace hub_admin
}  // namespace obduck
