#pragma once

// The cryptographic primitives the frozen radio wire format needs, behind one thin
// interface.
//
// Why an interface at all: docs/14-wire-format.md is normative about SHA-256, HMAC-SHA256,
// HKDF and ChaCha20-Poly1305, and PROJECT.md invariant 9's reasoning applies here too - the
// protocol logic above this header must stay host-testable whichever provider is underneath.
// So the declarations below are the contract, and a backend .cpp satisfies it.
//
// Backends today:
//
//   mbedtls    src/crypto_mbedtls.cpp - the default on both builds, and what D-057 selects.
//              From ESP-IDF on the device; from lib_firmware/third_party/mbedtls, vendored,
//              on the host.
//   portable   src/crypto_portable.cpp - self-contained FIPS 180-4 / RFC 2104 / RFC 5869 /
//              RFC 8439 code with no third-party dependency. Not what ships: it is kept
//              selectable as the cross-check, because two independent implementations
//              passing the same known-answer vectors say more than either one alone.
//
// Selected by the CMake cache variable OBDUCK_CRYPTO_BACKEND. Adding a backend means one
// .cpp and one branch in CMakeLists.txt; nothing above this header changes. backend_name()
// reports which one is linked so a vector run says what it actually proved.
//
// Allocation. sha256(), aead_seal() and aead_open() - the RT path - work in caller-supplied
// or stack storage and allocate nothing, which is what lets the RT path use them (CLAUDE.md,
// PROJECT.md). hmac_sha256(), hkdf_extract() and hkdf_expand() are allocation-free in the
// `portable` backend, but the `mbedtls` backend's md layer calloc()s a small context
// internally; those three run at provisioning and join, never per frame (D-057).

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace crypto {

constexpr std::size_t SHA256_DIGEST_BYTES = 32;
constexpr std::size_t SHA256_BLOCK_BYTES = 64;

// ChaCha20-Poly1305 as specified by RFC 8439: 256-bit key, 96-bit nonce, 128-bit tag.
constexpr std::size_t AEAD_KEY_BYTES = 32;
constexpr std::size_t AEAD_NONCE_BYTES = 12;
constexpr std::size_t AEAD_TAG_BYTES = 16;

// RFC 5869: HKDF-Expand can emit at most 255 * HashLen octets.
constexpr std::size_t HKDF_MAX_OUTPUT_BYTES = 255 * SHA256_DIGEST_BYTES;

using Sha256Digest = std::array<uint8_t, SHA256_DIGEST_BYTES>;
using AeadKey = std::array<uint8_t, AEAD_KEY_BYTES>;
using AeadNonce = std::array<uint8_t, AEAD_NONCE_BYTES>;
using AeadTag = std::array<uint8_t, AEAD_TAG_BYTES>;

// Which backend is linked into this build. Stable, lowercase, never parsed for behaviour -
// it exists so a vector run can report what it proved.
const char* backend_name();

void sha256(const uint8_t* data, std::size_t length, Sha256Digest& digest_out);

void hmac_sha256(const uint8_t* key, std::size_t key_length, const uint8_t* data,
                 std::size_t data_length, Sha256Digest& mac_out);

// RFC 5869 HKDF-Extract. A zero-length salt is legal in RFC 5869 but is never correct in
// this project: docs/14-wire-format.md forbids substituting a zero salt.
void hkdf_extract(const uint8_t* salt, std::size_t salt_length, const uint8_t* ikm,
                  std::size_t ikm_length, Sha256Digest& prk_out);

// RFC 5869 HKDF-Expand. Returns false for a zero-length or over-long request rather than
// emitting a short key.
bool hkdf_expand(const Sha256Digest& prk, const uint8_t* info, std::size_t info_length,
                 uint8_t* output, std::size_t output_length);

// RFC 8439 AEAD_CHACHA20_POLY1305.
//
// `ciphertext_out` must have room for `plaintext_length` bytes and `tag_out` for
// AEAD_TAG_BYTES. `ciphertext_out` may alias `plaintext`. Returns false only on an
// argument the backend cannot honour; it never fails "sometimes" for the same input.
bool aead_seal(const AeadKey& key, const AeadNonce& nonce, const uint8_t* aad,
               std::size_t aad_length, const uint8_t* plaintext, std::size_t plaintext_length,
               uint8_t* ciphertext_out, uint8_t* tag_out);

// Returns false when the tag does not verify, and writes nothing to `plaintext_out` in that
// case. The tag comparison is constant time.
bool aead_open(const AeadKey& key, const AeadNonce& nonce, const uint8_t* aad,
               std::size_t aad_length, const uint8_t* ciphertext, std::size_t ciphertext_length,
               const uint8_t* tag, uint8_t* plaintext_out);

// Timing-independent comparison. Use it for every secret, tag, nonce and proof.
bool constant_time_equal(const uint8_t* left, const uint8_t* right, std::size_t length);

// Overwrite key material. Written so a compiler cannot elide it as a dead store.
void secure_zero(void* data, std::size_t length);

}  // namespace crypto
}  // namespace obduck
