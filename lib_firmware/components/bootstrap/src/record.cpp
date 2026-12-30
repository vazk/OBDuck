#include "obduck/bootstrap/record.hpp"

#include <cstring>

namespace obduck {
namespace bootstrap {
namespace {

// The longest expand label, 33 bytes, plus its 0x00.
constexpr std::size_t MAX_LABEL_BYTES = 40;

bool printable(const char* text, std::size_t length) {
    for (std::size_t index = 0; index < length; ++index) {
        const uint8_t value = static_cast<uint8_t>(text[index]);
        if (value < 0x20 || value > 0x7E) {
            return false;
        }
    }
    return true;
}

bool expand_label(const crypto::Sha256Digest& prk, const char* label, crypto::AeadKey& key_out) {
    uint8_t info[MAX_LABEL_BYTES] = {};
    const std::size_t length = std::strlen(label);
    std::memcpy(info, label, length);
    info[length] = 0x00;
    return crypto::hkdf_expand(prk, info, length + 1, key_out.data(), key_out.size());
}

}  // namespace

const char TRANSCRIPT_LABEL[] = "OBDuck/pake/transcript/v1";
const char CONSOLE_TO_DEVICE_LABEL[] = "OBDuck/pake/console-to-device/v1";
const char DEVICE_TO_CONSOLE_LABEL[] = "OBDuck/pake/device-to-console/v1";

std::size_t encode_discovery(const Discovery& discovery, uint8_t* out, std::size_t capacity) {
    if (out == nullptr || discovery.hw_rev_length > Discovery::MAX_HW_REV_BYTES ||
        !printable(discovery.hw_rev, discovery.hw_rev_length)) {
        return 0;
    }
    const std::size_t length = Discovery::FIXED_BYTES + discovery.hw_rev_length;
    if (capacity < length) {
        return 0;
    }
    out[0] = discovery.suite;
    out[1] = discovery.device_role;
    out[2] = discovery.window_seconds_left;
    out[3] = discovery.hw_rev_length;
    out[4] = static_cast<uint8_t>(discovery.capabilities & 0xFF);
    out[5] = static_cast<uint8_t>((discovery.capabilities >> 8) & 0xFF);
    out[6] = static_cast<uint8_t>((discovery.capabilities >> 16) & 0xFF);
    out[7] = static_cast<uint8_t>((discovery.capabilities >> 24) & 0xFF);
    std::memcpy(out + Discovery::FIXED_BYTES, discovery.hw_rev, discovery.hw_rev_length);
    return length;
}

bool parse_discovery(const uint8_t* body, std::size_t length, Discovery& discovery_out) {
    if (body == nullptr || length < Discovery::FIXED_BYTES) {
        return false;
    }
    const uint8_t hw_rev_length = body[3];
    if (hw_rev_length > Discovery::MAX_HW_REV_BYTES ||
        length < Discovery::FIXED_BYTES + hw_rev_length) {
        return false;
    }
    const char* hw_rev = reinterpret_cast<const char*>(body + Discovery::FIXED_BYTES);
    if (!printable(hw_rev, hw_rev_length)) {
        return false;
    }
    discovery_out.suite = body[0];
    discovery_out.device_role = body[1];
    discovery_out.window_seconds_left = body[2];
    discovery_out.hw_rev_length = hw_rev_length;
    discovery_out.capabilities = static_cast<uint32_t>(body[4]) | (static_cast<uint32_t>(body[5]) << 8) |
                                 (static_cast<uint32_t>(body[6]) << 16) |
                                 (static_cast<uint32_t>(body[7]) << 24);
    std::memset(discovery_out.hw_rev, 0, sizeof(discovery_out.hw_rev));
    std::memcpy(discovery_out.hw_rev, hw_rev, hw_rev_length);
    return true;
}

void transcript_hash(const Transcript& transcript, crypto::Sha256Digest& th_out) {
    constexpr std::size_t LABEL_BYTES = sizeof(TRANSCRIPT_LABEL);  // the label and its 0x00
    constexpr std::size_t TOTAL = LABEL_BYTES + SESSION_ID_BYTES + 1 + SALT_BYTES + 2 * GROUP_BYTES +
                                  2 * PROOF_BYTES;
    uint8_t input[TOTAL];
    std::size_t offset = 0;
    std::memcpy(input, TRANSCRIPT_LABEL, LABEL_BYTES);
    offset += LABEL_BYTES;
    std::memcpy(input + offset, transcript.session_id.data(), SESSION_ID_BYTES);
    offset += SESSION_ID_BYTES;
    input[offset] = transcript.suite;
    offset += 1;
    std::memcpy(input + offset, transcript.salt, SALT_BYTES);
    offset += SALT_BYTES;
    std::memcpy(input + offset, transcript.a, GROUP_BYTES);
    offset += GROUP_BYTES;
    std::memcpy(input + offset, transcript.b, GROUP_BYTES);
    offset += GROUP_BYTES;
    std::memcpy(input + offset, transcript.m1, PROOF_BYTES);
    offset += PROOF_BYTES;
    std::memcpy(input + offset, transcript.m2, PROOF_BYTES);
    offset += PROOF_BYTES;
    crypto::sha256(input, offset, th_out);
}

void SessionKeys::wipe() {
    crypto::secure_zero(console_to_device.data(), console_to_device.size());
    crypto::secure_zero(device_to_console.data(), device_to_console.size());
}

bool derive_session_keys(const crypto::Sha256Digest& th, const uint8_t srp_key[SRP_KEY_BYTES],
                         SessionKeys& keys_out, crypto::Sha256Digest* prk_out) {
    crypto::Sha256Digest prk = {};
    crypto::hkdf_extract(th.data(), th.size(), srp_key, SRP_KEY_BYTES, prk);
    const bool ok = expand_label(prk, CONSOLE_TO_DEVICE_LABEL, keys_out.console_to_device) &&
                    expand_label(prk, DEVICE_TO_CONSOLE_LABEL, keys_out.device_to_console);
    if (prk_out != nullptr) {
        *prk_out = prk;
    }
    crypto::secure_zero(prk.data(), prk.size());
    if (!ok) {
        keys_out.wipe();
    }
    return ok;
}

void record_nonce(Direction direction, uint16_t seq, crypto::AeadNonce& nonce_out) {
    nonce_out.fill(0);
    nonce_out[0] = static_cast<uint8_t>(direction);
    // u32 little-endian at bytes 3-6; seq is u16, so its upper two bytes are zero.
    nonce_out[3] = static_cast<uint8_t>(seq & 0xFF);
    nonce_out[4] = static_cast<uint8_t>(seq >> 8);
}

std::size_t seal_record(const crypto::AeadKey& key, Direction direction, uint16_t seq,
                        const uint8_t aad[AAD_BYTES], const uint8_t* inner,
                        std::size_t inner_length, uint8_t* out, std::size_t capacity) {
    if (out == nullptr || inner_length > MAX_INNER_BYTES ||
        capacity < inner_length + crypto::AEAD_TAG_BYTES || (inner == nullptr && inner_length > 0)) {
        return 0;
    }
    crypto::AeadNonce nonce;
    record_nonce(direction, seq, nonce);
    static const uint8_t NOTHING[1] = {0};
    const uint8_t* plaintext = inner_length > 0 ? inner : NOTHING;
    if (!crypto::aead_seal(key, nonce, aad, AAD_BYTES, plaintext, inner_length, out,
                           out + inner_length)) {
        return 0;
    }
    return inner_length + crypto::AEAD_TAG_BYTES;
}

bool open_record(const crypto::AeadKey& key, Direction direction, uint16_t seq,
                 const uint8_t aad[AAD_BYTES], const uint8_t* sealed, std::size_t sealed_length,
                 uint8_t* inner_out, std::size_t& inner_length_out) {
    inner_length_out = 0;
    if (sealed == nullptr || inner_out == nullptr || sealed_length < crypto::AEAD_TAG_BYTES ||
        sealed_length > MAX_MESSAGE_BYTES) {
        return false;
    }
    const std::size_t ciphertext_length = sealed_length - crypto::AEAD_TAG_BYTES;
    crypto::AeadNonce nonce;
    record_nonce(direction, seq, nonce);
    if (!crypto::aead_open(key, nonce, aad, AAD_BYTES, sealed, ciphertext_length,
                           sealed + ciphertext_length, inner_out)) {
        return false;
    }
    inner_length_out = ciphertext_length;
    return true;
}

}  // namespace bootstrap
}  // namespace obduck
