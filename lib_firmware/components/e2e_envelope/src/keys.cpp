#include "obduck/e2e_envelope/keys.hpp"

#include <cstring>

namespace obduck {
namespace e2e_envelope {
namespace {

// The longest label either purpose names is under 64 bytes; with its 0x00 and two IDs the salt
// input fits 128.
constexpr std::size_t MAX_LABEL_BYTES = 95;
constexpr std::size_t MAX_SALT_INPUT_BYTES = MAX_LABEL_BYTES + 1 + 2 * ID_BYTES;
constexpr std::size_t MAX_INFO_BYTES = MAX_LABEL_BYTES + 1;

// `label` || 0x00 into `buffer`. 0 when the label is too long for the buffer.
std::size_t put_label(uint8_t* buffer, std::size_t capacity, const char* label) {
    const std::size_t length = std::strlen(label);
    if (length + 1 > capacity) {
        return 0;
    }
    std::memcpy(buffer, label, length);
    buffer[length] = 0x00;  // the one explicit delimiter the specification requires
    return length + 1;
}

}  // namespace

KeyContext::~KeyContext() {
    wipe();
}

void KeyContext::wipe() {
    crypto::secure_zero(salt_.data(), salt_.size());
    crypto::secure_zero(prk_.data(), prk_.size());
    established_ = false;
}

void KeyContext::begin(const char* salt_label, const Id& project_id, const Id& target_id,
                       const RootKey& root) {
    wipe();
    if (salt_label == nullptr) {
        return;
    }

    // salt = SHA-256(label || 0x00 || project_id || target_id). Never a zero salt.
    uint8_t salt_input[MAX_SALT_INPUT_BYTES] = {};
    std::size_t offset = put_label(salt_input, MAX_LABEL_BYTES + 1, salt_label);
    if (offset == 0) {
        return;
    }
    std::memcpy(salt_input + offset, project_id.data(), ID_BYTES);
    offset = offset + ID_BYTES;
    std::memcpy(salt_input + offset, target_id.data(), ID_BYTES);
    offset = offset + ID_BYTES;
    crypto::sha256(salt_input, offset, salt_);
    crypto::secure_zero(salt_input, sizeof(salt_input));

    // Extract always runs. The root is the IKM, never an envelope key itself.
    crypto::hkdf_extract(salt_.data(), salt_.size(), root.data(), root.size(), prk_);
    established_ = true;
}

bool KeyContext::expand(const char* label, crypto::AeadKey& key_out) const {
    if (!established_ || label == nullptr) {
        return false;
    }
    uint8_t info[MAX_INFO_BYTES] = {};
    const std::size_t length = put_label(info, sizeof(info), label);
    if (length == 0) {
        return false;
    }
    // One expand per key, exactly as long as the key: never a slice of a longer output.
    const bool ok = crypto::hkdf_expand(prk_, info, length, key_out.data(), key_out.size());
    crypto::secure_zero(info, sizeof(info));
    if (!ok) {
        crypto::secure_zero(key_out.data(), key_out.size());
    }
    return ok;
}

}  // namespace e2e_envelope
}  // namespace obduck
