// mbedTLS backend for obduck::crypto - the backend D-057 selects, on both builds.
//
// One implementation on the laptop and in the car, so the host tests exercise the code that
// ships. Where the bytes come from:
//
//   sha256()        mbedtls_sha256_*        stack context; the S3 accelerates this one
//   hmac_sha256()   mbedtls_md_hmac         the md layer's HMAC over SHA-256
//   hkdf_extract()  mbedtls_hkdf_extract    RFC 5869, which is HMAC above
//   hkdf_expand()   mbedtls_hkdf_expand     RFC 5869
//   aead_seal()     mbedtls_chachapoly_*    RFC 8439, stack context, no ChaCha engine on S3
//   aead_open()     mbedtls_chachapoly_*    two passes - see the comment on aead_open()
//
// Device: mbedTLS ships with ESP-IDF, so the firmware gains no new dependency; the
// component's Kconfig selects the four CONFIG_MBEDTLS_* modules it needs.
// Host: the same upstream 3.6.6 base, vendored under lib_firmware/third_party/mbedtls so
// `make host-test` still builds offline from a clean checkout. See that directory's
// README.md for provenance and the component README for the decision.
//
// Allocation. The RT path - sha256(), aead_seal(), aead_open() - is entirely stack: an
// mbedtls_sha256_context and an mbedtls_chachapoly_context are plain structs and the AEAD
// scratch window below is a fixed array. hmac_sha256(), hkdf_extract() and hkdf_expand() do
// allocate: mbedtls_md_setup() calloc()s a small md context internally, and there is no
// stack-only HMAC in mbedTLS's public API. Those three run at provisioning and join (D-057),
// never per frame.

#include "obduck/crypto/crypto.hpp"

#include "mbedtls/chachapoly.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"

// mbedtls/constant_time.h is the one public mbedTLS header in 3.6.6 with no
// `extern "C"` guard of its own, so C++ mangles mbedtls_ct_memcmp() and the link fails with
// the symbol present in the archive. Reported here rather than patched into the vendored
// copy, which stays byte-identical to upstream. Remove this wrapper if upstream adds the
// guard; a plain include will simply work.
extern "C" {
#include "mbedtls/constant_time.h"
}

#include <cstdlib>

#if !defined(MBEDTLS_MD_C) || !defined(MBEDTLS_SHA256_C) || !defined(MBEDTLS_HKDF_C) || \
    !defined(MBEDTLS_CHACHA20_C) || !defined(MBEDTLS_POLY1305_C) || !defined(MBEDTLS_CHACHAPOLY_C)
#error "The obduck::crypto mbedtls backend needs MBEDTLS_MD_C, MBEDTLS_SHA256_C, \
MBEDTLS_HKDF_C, MBEDTLS_CHACHA20_C, MBEDTLS_POLY1305_C and MBEDTLS_CHACHAPOLY_C. On the host \
these come from src/obduck_mbedtls_config.h; under ESP-IDF they come from sdkconfig, where \
all four of the last are 'default n' - the component's Kconfig selects them, so reaching \
this line means the component was compiled outside its own build."
#endif

namespace obduck {
namespace crypto {
namespace {

// A valid, readable address to hand mbedTLS for a zero-length buffer. mbedTLS tolerates a
// null pointer with a zero length today, but a caller passing nullptr is not a reason to
// rely on that, and pointer arithmetic on nullptr is undefined even when the offset is 0.
const uint8_t EMPTY_BUFFER[1] = {0};

// How much plaintext aead_open() is willing to produce and discard at a time while it is
// still only computing a tag. Fixed, on the stack, and sized to one ChaCha20 block.
constexpr std::size_t OPEN_SCRATCH_BYTES = 64;

const uint8_t* buffer_or_empty(const uint8_t* data, std::size_t length) {
    return (length > 0) ? data : EMPTY_BUFFER;
}

// sha256(), hmac_sha256() and hkdf_extract() return void, so an mbedTLS failure here has no
// channel to be reported on. The two ways out are to emit a digest that is wrong but
// plausible - a zero MAC, a predictable key - or to stop. This project's whole posture is
// that a value you cannot prove is not a value (PROJECT.md invariants 1 and 13), so it
// stops: a hard fault on the host is a crashed test, and on the device an ESP-IDF panic
// with a backtrace.
//
// What can actually reach it: a calloc() failure inside mbedtls_md_setup(), or an error out
// of an accelerated SHA-256 port. Not reachable from any argument this interface accepts.
[[noreturn]] void crypto_fault() {
    std::abort();
}

void require_ok(int mbedtls_status) {
    if (mbedtls_status != 0) {
        crypto_fault();
    }
}

const mbedtls_md_info_t* sha256_md_info() {
    const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (info == nullptr) {
        crypto_fault();
    }
    return info;
}

// Runs the Poly1305 half of RFC 8439 over aad || ciphertext without letting the plaintext
// reach the caller. The ChaCha20 output of this pass goes into `discarded` and is thrown
// away; `context` must already have its key set.
bool compute_expected_tag(mbedtls_chachapoly_context& context, const AeadNonce& nonce,
                          const uint8_t* aad, std::size_t aad_length, const uint8_t* ciphertext,
                          std::size_t ciphertext_length, AeadTag& tag_out) {
    if (mbedtls_chachapoly_starts(&context, nonce.data(), MBEDTLS_CHACHAPOLY_DECRYPT) != 0) {
        return false;
    }
    if (mbedtls_chachapoly_update_aad(&context, buffer_or_empty(aad, aad_length), aad_length) !=
        0) {
        return false;
    }

    uint8_t discarded[OPEN_SCRATCH_BYTES] = {};
    const uint8_t* cursor = buffer_or_empty(ciphertext, ciphertext_length);
    std::size_t remaining = ciphertext_length;
    bool ok = true;

    // At least one update() call even for an empty ciphertext, so the AAD is padded exactly
    // where mbedtls_chachapoly_encrypt_and_tag() pads it.
    do {
        const std::size_t chunk =
            (remaining < OPEN_SCRATCH_BYTES) ? remaining : OPEN_SCRATCH_BYTES;
        if (mbedtls_chachapoly_update(&context, chunk, cursor, discarded) != 0) {
            ok = false;
            break;
        }
        cursor = cursor + chunk;
        remaining = remaining - chunk;
    } while (remaining > 0);

    if (ok) {
        ok = mbedtls_chachapoly_finish(&context, tag_out.data()) == 0;
    }

    secure_zero(discarded, sizeof(discarded));
    return ok;
}

}  // namespace

const char* backend_name() {
    return "mbedtls";
}

void sha256(const uint8_t* data, std::size_t length, Sha256Digest& digest_out) {
    mbedtls_sha256_context context;
    mbedtls_sha256_init(&context);

    require_ok(mbedtls_sha256_starts(&context, 0));
    require_ok(mbedtls_sha256_update(&context, buffer_or_empty(data, length), length));
    require_ok(mbedtls_sha256_finish(&context, digest_out.data()));

    mbedtls_sha256_free(&context);
}

void hmac_sha256(const uint8_t* key, std::size_t key_length, const uint8_t* data,
                 std::size_t data_length, Sha256Digest& mac_out) {
    require_ok(mbedtls_md_hmac(sha256_md_info(), buffer_or_empty(key, key_length), key_length,
                               buffer_or_empty(data, data_length), data_length, mac_out.data()));
}

void hkdf_extract(const uint8_t* salt, std::size_t salt_length, const uint8_t* ikm,
                  std::size_t ikm_length, Sha256Digest& prk_out) {
    // An empty salt is passed through as an empty HMAC key rather than as nullptr. RFC 5869
    // and mbedTLS both substitute HashLen zero bytes there, and HMAC pads either to the same
    // 64 zero bytes, so the PRK is the same value by both routes - RFC 5869 appendix A.3
    // pins it.
    require_ok(mbedtls_hkdf_extract(sha256_md_info(), buffer_or_empty(salt, salt_length),
                                    salt_length, buffer_or_empty(ikm, ikm_length), ikm_length,
                                    prk_out.data()));
}

bool hkdf_expand(const Sha256Digest& prk, const uint8_t* info, std::size_t info_length,
                 uint8_t* output, std::size_t output_length) {
    // These are the interface's rules, not mbedTLS's: mbedtls_hkdf_expand() treats a
    // zero-length request as a successful no-op, and this interface refuses it rather than
    // hand a caller a key it never wrote.
    if (output == nullptr || output_length == 0 || output_length > HKDF_MAX_OUTPUT_BYTES) {
        return false;
    }
    if (info == nullptr && info_length > 0) {
        return false;
    }

    return mbedtls_hkdf_expand(sha256_md_info(), prk.data(), prk.size(),
                               buffer_or_empty(info, info_length), info_length, output,
                               output_length) == 0;
}

bool aead_seal(const AeadKey& key, const AeadNonce& nonce, const uint8_t* aad,
               std::size_t aad_length, const uint8_t* plaintext, std::size_t plaintext_length,
               uint8_t* ciphertext_out, uint8_t* tag_out) {
    if (tag_out == nullptr) {
        return false;
    }
    if (aad == nullptr && aad_length > 0) {
        return false;
    }
    if (plaintext_length > 0 && (plaintext == nullptr || ciphertext_out == nullptr)) {
        return false;
    }

    uint8_t unused_output[1] = {0};
    uint8_t* output = (plaintext_length > 0) ? ciphertext_out : unused_output;

    mbedtls_chachapoly_context context;
    mbedtls_chachapoly_init(&context);

    bool ok = mbedtls_chachapoly_setkey(&context, key.data()) == 0;
    if (ok) {
        ok = mbedtls_chachapoly_encrypt_and_tag(
                 &context, plaintext_length, nonce.data(), buffer_or_empty(aad, aad_length),
                 aad_length, buffer_or_empty(plaintext, plaintext_length), output, tag_out) == 0;
    }

    mbedtls_chachapoly_free(&context);
    return ok;
}

bool aead_open(const AeadKey& key, const AeadNonce& nonce, const uint8_t* aad,
               std::size_t aad_length, const uint8_t* ciphertext, std::size_t ciphertext_length,
               const uint8_t* tag, uint8_t* plaintext_out) {
    if (tag == nullptr) {
        return false;
    }
    if (aad == nullptr && aad_length > 0) {
        return false;
    }
    if (ciphertext_length > 0 && (ciphertext == nullptr || plaintext_out == nullptr)) {
        return false;
    }

    // Two passes, and the reason is the contract in crypto.hpp: nothing is written to
    // `plaintext_out` unless the tag verifies. mbedtls_chachapoly_auth_decrypt() on its own
    // cannot honour that - it writes the plaintext first and zeroizes the buffer afterwards
    // if the tag fails, which overwrites whatever the caller had there. So the tag is
    // computed first against a discarded scratch window, and the caller's buffer is only
    // touched once it has verified.
    //
    // The cost is a second ChaCha20 pass over the ciphertext on receive: a handful of
    // microseconds for a frame of this size, against a guarantee that a failed open leaves
    // the caller exactly where it was. The alternative - reimplementing the RFC 8439 2.8.1
    // padding on top of mbedtls_poly1305 to get the tag without a keystream - would put this
    // file's own framing between the caller and mbedTLS, which is the thing the backend
    // exists to avoid.
    mbedtls_chachapoly_context context;
    mbedtls_chachapoly_init(&context);

    AeadTag expected_tag = {};
    bool authenticated = false;

    if (mbedtls_chachapoly_setkey(&context, key.data()) == 0 &&
        compute_expected_tag(context, nonce, aad, aad_length, ciphertext, ciphertext_length,
                             expected_tag)) {
        authenticated = constant_time_equal(expected_tag.data(), tag, AEAD_TAG_BYTES);
    }
    secure_zero(expected_tag.data(), expected_tag.size());

    if (!authenticated) {
        mbedtls_chachapoly_free(&context);
        return false;
    }

    // Second pass. mbedTLS checks the tag again for itself here, so the plaintext is only
    // produced if both this file and mbedtls_chachapoly_auth_decrypt() agree it is authentic.
    uint8_t unused_output[1] = {0};
    uint8_t* output = (ciphertext_length > 0) ? plaintext_out : unused_output;

    const bool opened = mbedtls_chachapoly_auth_decrypt(
                            &context, ciphertext_length, nonce.data(),
                            buffer_or_empty(aad, aad_length), aad_length, tag,
                            buffer_or_empty(ciphertext, ciphertext_length), output) == 0;

    mbedtls_chachapoly_free(&context);
    return opened;
}

bool constant_time_equal(const uint8_t* left, const uint8_t* right, std::size_t length) {
    if (left == nullptr || right == nullptr) {
        return false;
    }

    // mbedtls_ct_memcmp() reads both buffers in full through volatile pointers, so the
    // compiler may not turn it into an early-exit prefix comparison.
    return mbedtls_ct_memcmp(left, right, length) == 0;
}

void secure_zero(void* data, std::size_t length) {
    if (data == nullptr || length == 0) {
        return;
    }

    mbedtls_platform_zeroize(data, length);
}

}  // namespace crypto
}  // namespace obduck
