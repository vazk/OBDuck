#include "obduck/pair_keys/pair_keys.hpp"

#include <cstring>

namespace obduck {
namespace pair_keys {
namespace {

// The longest info string is JOIN_PROOF_LABEL (31 bytes) + 0x00 + two 16-byte IDs.
constexpr std::size_t MAX_INFO_BYTES = 64;

// SALT_LABEL + 0x00 + project_id + low_id + high_id.
constexpr std::size_t MAX_SALT_INPUT_BYTES = 96;

std::size_t append(uint8_t* buffer, std::size_t offset, const void* data, std::size_t length) {
    std::memcpy(buffer + offset, data, length);
    return offset + length;
}

std::size_t append_label(uint8_t* buffer, std::size_t offset, const char* label) {
    const std::size_t length = std::strlen(label);
    const std::size_t next = append(buffer, offset, label, length);
    buffer[next] = 0x00;  // the one explicit delimiter the specification requires
    return next + 1;
}

// Builds `label || 0x00 || first || second` and expands it. One helper for all three
// expands, so a label can never accidentally be used without its delimiter.
bool expand_with_two_ids(const crypto::Sha256Digest& prk, const char* label,
                         const DeviceId& first, const DeviceId& second, uint8_t* output,
                         std::size_t output_length) {
    uint8_t info[MAX_INFO_BYTES] = {};
    std::size_t offset = append_label(info, 0, label);
    offset = append(info, offset, first.data(), first.size());
    offset = append(info, offset, second.data(), second.size());

    const bool ok = crypto::hkdf_expand(prk, info, offset, output, output_length);
    crypto::secure_zero(info, sizeof(info));
    return ok;
}

bool is_pair_member(const PairContext& context, const DeviceId& device_id) {
    return compare_device_ids(device_id, context.low_id()) == 0 ||
           compare_device_ids(device_id, context.high_id()) == 0;
}

}  // namespace

const char SALT_LABEL[] = "OBDuck/pair-root/salt/v1";
const char CTL_LABEL[] = "OBDuck/pair-root/ctl/v1";
const char ESPNOW_LMK_LABEL[] = "OBDuck/pair-root/espnow-lmk/v1";
const char JOIN_PROOF_LABEL[] = "OBDuck/pair-root/join-proof/v1";

const char* derive_status_name(DeriveStatus status) {
    switch (status) {
        case DeriveStatus::OK:
            return "OK";
        case DeriveStatus::EQUAL_DEVICE_IDS:
            return "EQUAL_DEVICE_IDS";
        case DeriveStatus::PEER_NOT_IN_PAIR:
            return "PEER_NOT_IN_PAIR";
        case DeriveStatus::NOT_ESTABLISHED:
            return "NOT_ESTABLISHED";
        case DeriveStatus::INTERNAL_ERROR:
            return "INTERNAL_ERROR";
    }
    return "UNKNOWN";
}

int compare_device_ids(const DeviceId& left, const DeviceId& right) {
    return std::memcmp(left.data(), right.data(), DEVICE_ID_BYTES);
}

PairContext::~PairContext() {
    wipe();
}

void PairContext::wipe() {
    crypto::secure_zero(salt_.data(), salt_.size());
    crypto::secure_zero(prk_.data(), prk_.size());
    crypto::secure_zero(low_id_.data(), low_id_.size());
    crypto::secure_zero(high_id_.data(), high_id_.size());
    established_ = false;
}

DeriveStatus PairContext::begin(const ProjectId& project_id, const DeviceId& first,
                                const DeviceId& second, const PairRoot& pair_root) {
    wipe();

    const int order = compare_device_ids(first, second);
    if (order == 0) {
        return DeriveStatus::EQUAL_DEVICE_IDS;
    }

    const DeviceId& low = (order < 0) ? first : second;
    const DeviceId& high = (order < 0) ? second : first;
    low_id_ = low;
    high_id_ = high;

    // salt = SHA-256(label || 0x00 || project_id || low_id || high_id).
    // Never a zero salt, and never a textual UUID form of an ID.
    uint8_t salt_input[MAX_SALT_INPUT_BYTES] = {};
    std::size_t offset = append_label(salt_input, 0, SALT_LABEL);
    offset = append(salt_input, offset, project_id.data(), project_id.size());
    offset = append(salt_input, offset, low_id_.data(), low_id_.size());
    offset = append(salt_input, offset, high_id_.data(), high_id_.size());
    crypto::sha256(salt_input, offset, salt_);
    crypto::secure_zero(salt_input, sizeof(salt_input));

    // Extract always runs. The pair root is the IKM, never a packet key itself.
    crypto::hkdf_extract(salt_.data(), salt_.size(), pair_root.data(), pair_root.size(), prk_);

    established_ = true;
    return DeriveStatus::OK;
}

DeriveStatus derive_ctl_key(const PairContext& context, const DeviceId& sender_id,
                            const DeviceId& receiver_id, CtlKey& key_out) {
    if (!context.is_established()) {
        return DeriveStatus::NOT_ESTABLISHED;
    }
    if (compare_device_ids(sender_id, receiver_id) == 0) {
        return DeriveStatus::EQUAL_DEVICE_IDS;
    }
    if (!is_pair_member(context, sender_id) || !is_pair_member(context, receiver_id)) {
        return DeriveStatus::PEER_NOT_IN_PAIR;
    }

    if (!expand_with_two_ids(context.prk(), CTL_LABEL, sender_id, receiver_id, key_out.data(),
                             key_out.size())) {
        return DeriveStatus::INTERNAL_ERROR;
    }
    return DeriveStatus::OK;
}

DeriveStatus derive_espnow_lmk(const PairContext& context, EspnowLmk& lmk_out) {
    if (!context.is_established()) {
        return DeriveStatus::NOT_ESTABLISHED;
    }

    // Canonical order, so both ends of the edge derive the same link key.
    if (!expand_with_two_ids(context.prk(), ESPNOW_LMK_LABEL, context.low_id(), context.high_id(),
                             lmk_out.data(), lmk_out.size())) {
        return DeriveStatus::INTERNAL_ERROR;
    }
    return DeriveStatus::OK;
}

DeriveStatus derive_join_proof_key(const PairContext& context, const DeviceId& prover_id,
                                   const DeviceId& verifier_id, JoinProofKey& key_out) {
    if (!context.is_established()) {
        return DeriveStatus::NOT_ESTABLISHED;
    }
    if (compare_device_ids(prover_id, verifier_id) == 0) {
        return DeriveStatus::EQUAL_DEVICE_IDS;
    }
    if (!is_pair_member(context, prover_id) || !is_pair_member(context, verifier_id)) {
        return DeriveStatus::PEER_NOT_IN_PAIR;
    }

    if (!expand_with_two_ids(context.prk(), JOIN_PROOF_LABEL, prover_id, verifier_id,
                             key_out.data(), key_out.size())) {
        return DeriveStatus::INTERNAL_ERROR;
    }
    return DeriveStatus::OK;
}

}  // namespace pair_keys
}  // namespace obduck
