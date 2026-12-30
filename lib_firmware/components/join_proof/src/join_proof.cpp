#include "obduck/join_proof/join_proof.hpp"

#include "obduck/crypto/crypto.hpp"

#include <cstring>

namespace obduck {
namespace join_proof {
namespace {

// "OBDuck/join/v1" || 0x00 || the longest body before its tag.
constexpr std::size_t LABEL_BYTES = 15;
constexpr std::size_t MAX_TAG_INPUT_BYTES = LABEL_BYTES + MAX_BODY_BYTES - TAG_BYTES;

constexpr std::size_t PROJECT_ID_OFFSET = 4;
constexpr std::size_t PROVER_ID_OFFSET = 20;
constexpr std::size_t VERIFIER_ID_OFFSET = 36;
constexpr std::size_t TRANSACTION_ID_OFFSET = 52;
constexpr std::size_t PROJECT_REVISION_OFFSET = 68;
constexpr std::size_t BOOT_NONCE_OFFSET = 72;
constexpr std::size_t ACTIVE_REVISION_OFFSET = 88;
constexpr std::size_t DICTIONARY_OFFSET = 92;
constexpr std::size_t BROADCAST_KEY_OFFSET = 124;

void write_u32(uint8_t* out, uint32_t value) {
    out[0] = static_cast<uint8_t>(value & 0xFF);
    out[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    out[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    out[3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}

uint32_t read_u32(const uint8_t* in) {
    return static_cast<uint32_t>(in[0]) | (static_cast<uint32_t>(in[1]) << 8) |
           (static_cast<uint32_t>(in[2]) << 16) | (static_cast<uint32_t>(in[3]) << 24);
}

void write_head(BodyKind kind, uint8_t* out) {
    out[0] = static_cast<uint8_t>(kind);
    out[1] = VERSION;
    out[2] = 0;
    out[3] = 0;
}

template <std::size_t SIZE>
bool equal_ct(const std::array<uint8_t, SIZE>& left, const uint8_t* right) {
    return crypto::constant_time_equal(left.data(), right, SIZE);
}

// The two join keys of one edge: join_proof(prover, verifier) and join_proof(verifier, prover).
bool derive_edge_keys(const pair_keys::ProjectId& project_id, const pair_keys::DeviceId& prover_id,
                      const pair_keys::DeviceId& verifier_id, const pair_keys::PairRoot& pair_root,
                      pair_keys::JoinProofKey& proof_key_out, pair_keys::JoinProofKey& answer_key_out) {
    pair_keys::PairContext context;
    return context.begin(project_id, prover_id, verifier_id, pair_root) == pair_keys::DeriveStatus::OK &&
           pair_keys::derive_join_proof_key(context, prover_id, verifier_id, proof_key_out) ==
               pair_keys::DeriveStatus::OK &&
           pair_keys::derive_join_proof_key(context, verifier_id, prover_id, answer_key_out) ==
               pair_keys::DeriveStatus::OK;
}

VerifierOutcome refusal(obduck_ctl_StatusCode status, JoinDetail detail) {
    VerifierOutcome outcome;
    outcome.answer = VerifierOutcome::Answer::COMMAND_RESULT;
    outcome.status = status;
    outcome.detail = detail;
    return outcome;
}

}  // namespace

const char TAG_LABEL[] = "OBDuck/join/v1";
static_assert(sizeof(TAG_LABEL) == LABEL_BYTES, "the label and its 0x00");

void compute_tag(const pair_keys::JoinProofKey& key, const uint8_t* body, std::size_t length,
                 uint8_t tag_out[TAG_BYTES]) {
    uint8_t input[MAX_TAG_INPUT_BYTES];
    const std::size_t covered = length < MAX_BODY_BYTES - TAG_BYTES ? length : MAX_BODY_BYTES - TAG_BYTES;
    std::memcpy(input, TAG_LABEL, LABEL_BYTES);  // the label's own terminator is its 0x00
    std::memcpy(input + LABEL_BYTES, body, covered);
    crypto::Sha256Digest mac;
    crypto::hmac_sha256(key.data(), key.size(), input, LABEL_BYTES + covered, mac);
    std::memcpy(tag_out, mac.data(), TAG_BYTES);
    crypto::secure_zero(mac.data(), mac.size());
}

bool tag_verifies(const pair_keys::JoinProofKey& key, const uint8_t* body, std::size_t length) {
    if (body == nullptr || length <= TAG_BYTES || length > MAX_BODY_BYTES) {
        return false;
    }
    uint8_t expected[TAG_BYTES];
    compute_tag(key, body, length - TAG_BYTES, expected);
    const bool verified = crypto::constant_time_equal(expected, body + length - TAG_BYTES, TAG_BYTES);
    crypto::secure_zero(expected, sizeof(expected));
    return verified;
}

void write_fields(const JoinFields& fields, uint8_t* body) {
    std::memcpy(body + PROJECT_ID_OFFSET, fields.project_id.data(), fields.project_id.size());
    std::memcpy(body + PROVER_ID_OFFSET, fields.prover_id.data(), fields.prover_id.size());
    std::memcpy(body + VERIFIER_ID_OFFSET, fields.verifier_id.data(), fields.verifier_id.size());
    std::memcpy(body + TRANSACTION_ID_OFFSET, fields.transaction_id.data(), fields.transaction_id.size());
    write_u32(body + PROJECT_REVISION_OFFSET, fields.project_revision);
    std::memcpy(body + BOOT_NONCE_OFFSET, fields.verifier_boot_nonce.data(), fields.verifier_boot_nonce.size());
}

void read_fields(const uint8_t* body, JoinFields& fields_out) {
    std::memcpy(fields_out.project_id.data(), body + PROJECT_ID_OFFSET, fields_out.project_id.size());
    std::memcpy(fields_out.prover_id.data(), body + PROVER_ID_OFFSET, fields_out.prover_id.size());
    std::memcpy(fields_out.verifier_id.data(), body + VERIFIER_ID_OFFSET, fields_out.verifier_id.size());
    std::memcpy(fields_out.transaction_id.data(), body + TRANSACTION_ID_OFFSET, fields_out.transaction_id.size());
    fields_out.project_revision = read_u32(body + PROJECT_REVISION_OFFSET);
    std::memcpy(fields_out.verifier_boot_nonce.data(), body + BOOT_NONCE_OFFSET,
                fields_out.verifier_boot_nonce.size());
}

void read_accepted(const uint8_t* body, AcceptedFields& accepted_out) {
    accepted_out.active_revision = read_u32(body + ACTIVE_REVISION_OFFSET);
    std::memcpy(accepted_out.dictionary_sha256.data(), body + DICTIONARY_OFFSET, DICTIONARY_SHA256_BYTES);
    std::memcpy(accepted_out.broadcast_key.data(), body + BROADCAST_KEY_OFFSET, BROADCAST_KEY_BYTES);
}

std::size_t encode_join_proof(const pair_keys::JoinProofKey& key, const JoinFields& fields, uint8_t* out,
                              std::size_t capacity) {
    if (out == nullptr || capacity < JOIN_PROOF_BYTES) {
        return 0;
    }
    write_head(BodyKind::JOIN_PROOF, out);
    write_fields(fields, out);
    compute_tag(key, out, ECHO_END, out + ECHO_END);
    return JOIN_PROOF_BYTES;
}

std::size_t encode_join_accepted(const pair_keys::JoinProofKey& key, const uint8_t* echo,
                                 const AcceptedFields& accepted, uint8_t* out, std::size_t capacity) {
    if (out == nullptr || echo == nullptr || capacity < JOIN_ACCEPTED_BYTES) {
        return 0;
    }
    write_head(BodyKind::JOIN_ACCEPTED, out);
    std::memmove(out + ECHO_OFFSET, echo, ECHO_END - ECHO_OFFSET);
    write_u32(out + ACTIVE_REVISION_OFFSET, accepted.active_revision);
    std::memcpy(out + DICTIONARY_OFFSET, accepted.dictionary_sha256.data(), DICTIONARY_SHA256_BYTES);
    std::memcpy(out + BROADCAST_KEY_OFFSET, accepted.broadcast_key.data(), BROADCAST_KEY_BYTES);
    compute_tag(key, out, JOIN_ACCEPTED_BYTES - TAG_BYTES, out + JOIN_ACCEPTED_BYTES - TAG_BYTES);
    return JOIN_ACCEPTED_BYTES;
}

std::size_t encode_peer_confirmed(const pair_keys::JoinProofKey& key, const uint8_t* echo, uint8_t* out,
                                  std::size_t capacity) {
    if (out == nullptr || echo == nullptr || capacity < PEER_CONFIRMED_BYTES) {
        return 0;
    }
    write_head(BodyKind::PEER_CONFIRMED, out);
    std::memmove(out + ECHO_OFFSET, echo, ECHO_END - ECHO_OFFSET);
    compute_tag(key, out, ECHO_END, out + ECHO_END);
    return PEER_CONFIRMED_BYTES;
}

void fill_command_result(const VerifierOutcome& outcome, obduck_ctl_CommandResult& result_out) {
    result_out = obduck_ctl_CommandResult_init_zero;
    result_out.request_id = 0;
    result_out.status = outcome.status;
    result_out.detail_code = static_cast<uint32_t>(outcome.detail);
    result_out.state_revision = 0;
}

JoinVerifier::JoinVerifier(const pair_keys::ProjectId& project_id, const pair_keys::DeviceId& hub_id,
                           const BootNonce& boot_nonce, uint32_t active_revision,
                           const DictionarySha256& dictionary_sha256, const BroadcastKey& broadcast_key)
    : role_(VerifierRole::HUB),
      project_id_(project_id),
      own_id_(hub_id),
      boot_nonce_(boot_nonce),
      active_revision_(active_revision),
      dictionary_sha256_(dictionary_sha256),
      broadcast_key_(broadcast_key) {
}

JoinVerifier::JoinVerifier(const pair_keys::ProjectId& project_id, const pair_keys::DeviceId& bridge_id,
                           const BootNonce& boot_nonce)
    : role_(VerifierRole::BRIDGE), project_id_(project_id), own_id_(bridge_id), boot_nonce_(boot_nonce) {
}

JoinVerifier::~JoinVerifier() {
    for (Member& member : members_) {
        wipe(member);
    }
    crypto::secure_zero(broadcast_key_.data(), broadcast_key_.size());
}

void JoinVerifier::wipe(Member& member) {
    crypto::secure_zero(member.proof_key.data(), member.proof_key.size());
    crypto::secure_zero(member.answer_key.data(), member.answer_key.size());
    member = Member();
}

JoinVerifier::Member* JoinVerifier::find(const pair_keys::DeviceId& device_id) {
    for (Member& member : members_) {
        if (member.state != MemberState::NONE && member.device_id == device_id) {
            return &member;
        }
    }
    return nullptr;
}

const JoinVerifier::Member* JoinVerifier::find(const pair_keys::DeviceId& device_id) const {
    for (const Member& member : members_) {
        if (member.state != MemberState::NONE && member.device_id == device_id) {
            return &member;
        }
    }
    return nullptr;
}

bool JoinVerifier::add_member(MemberState state, const pair_keys::DeviceId& device_id,
                              const TransactionId& transaction_id, uint32_t project_revision,
                              const pair_keys::PairRoot& pair_root) {
    if (state == MemberState::NONE || find(device_id) != nullptr) {
        return false;
    }
    for (Member& member : members_) {
        if (member.state != MemberState::NONE) {
            continue;
        }
        if (!derive_edge_keys(project_id_, device_id, own_id_, pair_root, member.proof_key, member.answer_key)) {
            wipe(member);
            return false;
        }
        member.state = state;
        member.device_id = device_id;
        member.transaction_id = transaction_id;
        member.project_revision = project_revision;
        return true;
    }
    return false;
}

bool JoinVerifier::reboot(const BootNonce& boot_nonce) {
    if (role_ != VerifierRole::HUB) {
        return false;
    }
    boot_nonce_ = boot_nonce;
    for (Member& member : members_) {
        if (member.state == MemberState::PENDING) {
            wipe(member);
        }
    }
    return true;
}

MemberState JoinVerifier::member_state(const pair_keys::DeviceId& device_id, TransactionId* transaction_out) const {
    const Member* member = find(device_id);
    if (member == nullptr) {
        return MemberState::NONE;
    }
    if (transaction_out != nullptr) {
        *transaction_out = member->transaction_id;
    }
    return member->state;
}

VerifierOutcome JoinVerifier::handle(const pair_keys::DeviceId& authenticated_peer, const uint8_t* body,
                                     std::size_t length, uint8_t* answer_out, std::size_t capacity) {
    // 1. The authenticated peer is a pending or active member.
    Member* member = find(authenticated_peer);
    if (member == nullptr) {
        return refusal(obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED, JoinDetail::INVALID_IDENTIFIER);
    }
    // 2. kind, version, length, in that order.
    if (body == nullptr || length < 1 || body[0] != static_cast<uint8_t>(BodyKind::JOIN_PROOF)) {
        return refusal(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT, JoinDetail::MALFORMED_PAYLOAD);
    }
    if (length >= 2 && body[1] != VERSION) {
        return refusal(obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED_MAJOR, JoinDetail::NONE);
    }
    if (length != JOIN_PROOF_BYTES) {
        return refusal(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT, JoinDetail::MALFORMED_PAYLOAD);
    }
    JoinFields fields;
    read_fields(body, fields);
    // 3. prover_id is the authenticated peer.
    if (!crypto::constant_time_equal(fields.prover_id.data(), authenticated_peer.data(), authenticated_peer.size())) {
        return refusal(obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED, JoinDetail::INVALID_IDENTIFIER);
    }
    // 4. project_id and verifier_id are this verifier's.
    if (!equal_ct(project_id_, body + PROJECT_ID_OFFSET) || !equal_ct(own_id_, body + VERIFIER_ID_OFFSET)) {
        return refusal(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT, JoinDetail::WRONG_TARGET);
    }
    // 5. The tag, under join_proof(C, verifier).
    if (!tag_verifies(member->proof_key, body, length)) {
        return refusal(obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED, JoinDetail::JOIN_PROOF_INVALID);
    }
    // 6. The current boot nonce.
    if (!equal_ct(boot_nonce_, body + BOOT_NONCE_OFFSET)) {
        return refusal(obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE, JoinDetail::NONE);
    }
    // 7. The member's transaction and revision.
    if (!equal_ct(member->transaction_id, body + TRANSACTION_ID_OFFSET) ||
        fields.project_revision != member->project_revision) {
        return refusal(obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE, JoinDetail::TRANSACTION_MISMATCH);
    }

    const std::size_t needed = role_ == VerifierRole::HUB ? JOIN_ACCEPTED_BYTES : PEER_CONFIRMED_BYTES;
    if (answer_out == nullptr || capacity < needed) {
        return refusal(obduck_ctl_StatusCode_STATUS_CODE_INTERNAL_ERROR, JoinDetail::NONE);
    }

    // 8. Promote a pending member atomically; an active one is not changed.
    VerifierOutcome outcome;
    outcome.status = obduck_ctl_StatusCode_STATUS_CODE_OK;
    if (member->state == MemberState::PENDING) {
        member->state = MemberState::ACTIVE;
        outcome.promoted = true;
        if (role_ == VerifierRole::HUB) {
            active_revision_ = fields.project_revision;
        }
    }
    if (role_ == VerifierRole::HUB) {
        AcceptedFields accepted;
        accepted.active_revision = active_revision_;
        accepted.dictionary_sha256 = dictionary_sha256_;
        accepted.broadcast_key = broadcast_key_;
        outcome.answer = VerifierOutcome::Answer::JOIN_ACCEPTED;
        outcome.body_length =
            encode_join_accepted(member->answer_key, body + ECHO_OFFSET, accepted, answer_out, capacity);
        crypto::secure_zero(accepted.broadcast_key.data(), accepted.broadcast_key.size());
    } else {
        outcome.answer = VerifierOutcome::Answer::PEER_CONFIRMED;
        outcome.body_length = encode_peer_confirmed(member->answer_key, body + ECHO_OFFSET, answer_out, capacity);
    }
    return outcome;
}

const char* prover_verdict_name(ProverVerdict verdict) {
    switch (verdict) {
        case ProverVerdict::ACCEPT:
            return "accept";
        case ProverVerdict::IGNORE:
            return "ignore";
        case ProverVerdict::OUT_OF_SYNC:
            return "out_of_sync";
    }
    return "?";
}

JoinProver::~JoinProver() {
    wipe();
}

bool JoinProver::begin(VerifierRole verifier_role, const JoinFields& fields, const pair_keys::PairRoot& pair_root,
                       const DictionarySha256* own_dictionary_sha256) {
    wipe();
    if (verifier_role == VerifierRole::HUB && own_dictionary_sha256 == nullptr) {
        return false;
    }
    pair_keys::JoinProofKey proof_key = {};
    const bool derived =
        derive_edge_keys(fields.project_id, fields.prover_id, fields.verifier_id, pair_root, proof_key, answer_key_);
    if (derived) {
        encode_join_proof(proof_key, fields, proof_, sizeof(proof_));
        verifier_role_ = verifier_role;
        own_revision_ = fields.project_revision;
        if (own_dictionary_sha256 != nullptr) {
            own_dictionary_sha256_ = *own_dictionary_sha256;
        }
        ready_ = true;
    } else {
        wipe();
    }
    crypto::secure_zero(proof_key.data(), proof_key.size());
    return derived;
}

ProverVerdict JoinProver::judge(const uint8_t* answer, std::size_t length, BroadcastKey& broadcast_key_out) const {
    if (!ready_ || answer == nullptr) {
        return ProverVerdict::IGNORE;
    }
    const bool from_hub = verifier_role_ == VerifierRole::HUB;
    const std::size_t expected_length = from_hub ? JOIN_ACCEPTED_BYTES : PEER_CONFIRMED_BYTES;
    const BodyKind expected_kind = from_hub ? BodyKind::JOIN_ACCEPTED : BodyKind::PEER_CONFIRMED;
    if (length != expected_length || answer[0] != static_cast<uint8_t>(expected_kind)) {
        return ProverVerdict::IGNORE;
    }
    if (!tag_verifies(answer_key_, answer, length)) {
        return ProverVerdict::IGNORE;
    }
    if (!crypto::constant_time_equal(answer + ECHO_OFFSET, proof_ + ECHO_OFFSET, ECHO_END - ECHO_OFFSET)) {
        return ProverVerdict::IGNORE;
    }
    if (!from_hub) {
        return ProverVerdict::ACCEPT;
    }
    AcceptedFields accepted;
    read_accepted(answer, accepted);
    // D-084: a Hub of a higher revision is joined; one of a lower revision is not.
    if (accepted.active_revision < own_revision_) {
        crypto::secure_zero(accepted.broadcast_key.data(), accepted.broadcast_key.size());
        return ProverVerdict::IGNORE;
    }
    const bool same_dictionary =
        crypto::constant_time_equal(accepted.dictionary_sha256.data(), own_dictionary_sha256_.data(),
                                    DICTIONARY_SHA256_BYTES);
    if (same_dictionary) {
        broadcast_key_out = accepted.broadcast_key;
    }
    crypto::secure_zero(accepted.broadcast_key.data(), accepted.broadcast_key.size());
    return same_dictionary ? ProverVerdict::ACCEPT : ProverVerdict::OUT_OF_SYNC;
}

void JoinProver::wipe() {
    crypto::secure_zero(answer_key_.data(), answer_key_.size());
    crypto::secure_zero(proof_, sizeof(proof_));
    own_dictionary_sha256_.fill(0);
    own_revision_ = 0;
    ready_ = false;
}

}  // namespace join_proof
}  // namespace obduck
