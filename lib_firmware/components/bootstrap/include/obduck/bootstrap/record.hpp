#pragma once

// The V1 provisioning bootstrap's message bodies, its key schedule and its sealed records
// (D-096).
//
// Normative: docs/14-wire-format.md § "V1 provisioning bootstrap - frozen", subsections
// "DISCOVERY", "Key schedule and sealed records" and "Inner types".
//
//   TH    = SHA-256("OBDuck/pake/transcript/v1" || 0x00 || session_id (8) || suite (1) ||
//                   salt (16) || A (384) || B (384, padded) || M1 (64) || M2 (64))
//   prk   = HKDF-Extract-SHA256(salt = TH, IKM = K (64))
//   k_c2d = HKDF-Expand-SHA256(prk, "OBDuck/pake/console-to-device/v1" || 0x00, 32)
//   k_d2c = HKDF-Expand-SHA256(prk, "OBDuck/pake/device-to-console/v1" || 0x00, 32)
//
// A SEALED message is ChaCha20-Poly1305(key, nonce, AAD = frame bytes 0-13, inner) || tag,
// nonce = dir || 00 00 || seq (u32 LE) || 00 x 5, dir 0x01 Console to C, 0x02 C to Console.
// Each (key, nonce) protects one plaintext: C seals its answer to seq n once and resends the
// same bytes. Neither key is stored; both are erased at commit, abort, cancel or expiry.
//
// Nothing here allocates.

#include "obduck/bootstrap/frame.hpp"

#include "obduck/crypto/crypto.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bootstrap {

constexpr uint8_t SUITE_SRP6A_3072_SHA512 = 0x01;

constexpr std::size_t GROUP_BYTES = 384;
constexpr std::size_t SALT_BYTES = 16;
constexpr std::size_t PROOF_BYTES = 64;
constexpr std::size_t SRP_KEY_BYTES = 64;

constexpr std::size_t PAKE_START_BYTES = 1 + GROUP_BYTES;          // suite || A
constexpr std::size_t PAKE_CHALLENGE_BYTES = SALT_BYTES + GROUP_BYTES;  // salt || B
constexpr std::size_t PAKE_REJECT_BYTES = 2;                       // reason || attempts_left

// The largest inner message a sealed record carries: 2340 - 16.
constexpr std::size_t MAX_INNER_BYTES = MAX_MESSAGE_BYTES - crypto::AEAD_TAG_BYTES;

constexpr uint8_t MAX_FAILED_PROOFS = 3;

extern const char TRANSCRIPT_LABEL[];
extern const char CONSOLE_TO_DEVICE_LABEL[];
extern const char DEVICE_TO_CONSOLE_LABEL[];

enum class RejectReason : uint8_t {
    WRONG_PROOF = 1,
    LOCKED_OUT = 2,
    UNSUPPORTED_SUITE = 3,
    BAD_STATE = 4,
    BAD_PUBLIC_VALUE = 5
};

enum class InnerType : uint8_t {
    ERROR = 0x00,           // C to Console: u16 code
    PRODUCT_RECORD = 0x01,  // a docs/17 record without its CRC
    E2E_ENVELOPE = 0x02     // a class-11 envelope
};

enum class InnerError : uint16_t {
    UNSUPPORTED_INNER_TYPE = 1,
    EMPTY_INNER = 2
};

enum class Direction : uint8_t {
    CONSOLE_TO_DEVICE = 0x01,
    DEVICE_TO_CONSOLE = 0x02
};

// DISCOVERY's body. Every field is advisory and none is secret.
struct Discovery {
    static constexpr std::size_t FIXED_BYTES = 8;
    static constexpr std::size_t MAX_HW_REV_BYTES = 24;

    uint8_t suite = SUITE_SRP6A_3072_SHA512;
    uint8_t device_role = 0;          // control.proto DeviceRole; 3, Gauge, in V1
    uint8_t window_seconds_left = 0;  // 0 .. 120
    uint32_t capabilities = 0;        // zero in V1
    uint8_t hw_rev_length = 0;
    char hw_rev[MAX_HW_REV_BYTES] = {};
};

// Returns the body's length, or 0 when hw_rev is over 24 bytes or not printable ASCII, or
// `capacity` is too small.
std::size_t encode_discovery(const Discovery& discovery, uint8_t* out, std::size_t capacity);

// False when the body is shorter than its fields say or hw_rev is not printable ASCII. Bytes
// after hw_rev are ignored.
bool parse_discovery(const uint8_t* body, std::size_t length, Discovery& discovery_out);

// The transcript the key schedule binds, as it travelled: B left-padded to 384 bytes.
struct Transcript {
    SessionId session_id = {};
    uint8_t suite = SUITE_SRP6A_3072_SHA512;
    const uint8_t* salt = nullptr;  // SALT_BYTES
    const uint8_t* a = nullptr;     // GROUP_BYTES
    const uint8_t* b = nullptr;     // GROUP_BYTES, padded
    const uint8_t* m1 = nullptr;    // PROOF_BYTES
    const uint8_t* m2 = nullptr;    // PROOF_BYTES
};

void transcript_hash(const Transcript& transcript, crypto::Sha256Digest& th_out);

struct SessionKeys {
    crypto::AeadKey console_to_device = {};
    crypto::AeadKey device_to_console = {};

    void wipe();
};

// prk and both keys from TH and the SRP session key K. `prk_out` may be null; a test reads it.
bool derive_session_keys(const crypto::Sha256Digest& th, const uint8_t srp_key[SRP_KEY_BYTES],
                         SessionKeys& keys_out, crypto::Sha256Digest* prk_out);

void record_nonce(Direction direction, uint16_t seq, crypto::AeadNonce& nonce_out);

// Seals `inner` into `out` as ciphertext || tag. Returns the sealed length, or 0 when `inner`
// is over MAX_INNER_BYTES or `capacity` is too small. `aad` is the frame's bytes 0-13.
std::size_t seal_record(const crypto::AeadKey& key, Direction direction, uint16_t seq,
                        const uint8_t aad[AAD_BYTES], const uint8_t* inner,
                        std::size_t inner_length, uint8_t* out, std::size_t capacity);

// Opens a sealed message into `inner_out`, which holds MAX_INNER_BYTES. False when it is
// shorter than a tag, too long, or the tag does not verify; nothing is written then.
bool open_record(const crypto::AeadKey& key, Direction direction, uint16_t seq,
                 const uint8_t aad[AAD_BYTES], const uint8_t* sealed, std::size_t sealed_length,
                 uint8_t* inner_out, std::size_t& inner_length_out);

}  // namespace bootstrap
}  // namespace obduck
