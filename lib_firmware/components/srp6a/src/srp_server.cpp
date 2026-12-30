#include "obduck/srp6a/srp_server.hpp"

#include "obduck/crypto/crypto.hpp"

#include "esp_srp.h"

#include "mbedtls/bignum.h"
#include "mbedtls/sha512.h"

#include <cstring>

namespace obduck {
namespace srp6a {
namespace {

constexpr std::size_t HASH_BYTES = 64;

// RFC 5054 Appendix A, the 3072-bit group. The same bytes as esp_srp.c's N_3072; the host test
// checks them against the vector's N_hex.
const uint8_t GROUP_PRIME[GROUP_BYTES] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xC9, 0x0F, 0xDA, 0xA2, 0x21, 0x68, 0xC2, 0x34,
    0xC4, 0xC6, 0x62, 0x8B, 0x80, 0xDC, 0x1C, 0xD1, 0x29, 0x02, 0x4E, 0x08, 0x8A, 0x67, 0xCC, 0x74,
    0x02, 0x0B, 0xBE, 0xA6, 0x3B, 0x13, 0x9B, 0x22, 0x51, 0x4A, 0x08, 0x79, 0x8E, 0x34, 0x04, 0xDD,
    0xEF, 0x95, 0x19, 0xB3, 0xCD, 0x3A, 0x43, 0x1B, 0x30, 0x2B, 0x0A, 0x6D, 0xF2, 0x5F, 0x14, 0x37,
    0x4F, 0xE1, 0x35, 0x6D, 0x6D, 0x51, 0xC2, 0x45, 0xE4, 0x85, 0xB5, 0x76, 0x62, 0x5E, 0x7E, 0xC6,
    0xF4, 0x4C, 0x42, 0xE9, 0xA6, 0x37, 0xED, 0x6B, 0x0B, 0xFF, 0x5C, 0xB6, 0xF4, 0x06, 0xB7, 0xED,
    0xEE, 0x38, 0x6B, 0xFB, 0x5A, 0x89, 0x9F, 0xA5, 0xAE, 0x9F, 0x24, 0x11, 0x7C, 0x4B, 0x1F, 0xE6,
    0x49, 0x28, 0x66, 0x51, 0xEC, 0xE4, 0x5B, 0x3D, 0xC2, 0x00, 0x7C, 0xB8, 0xA1, 0x63, 0xBF, 0x05,
    0x98, 0xDA, 0x48, 0x36, 0x1C, 0x55, 0xD3, 0x9A, 0x69, 0x16, 0x3F, 0xA8, 0xFD, 0x24, 0xCF, 0x5F,
    0x83, 0x65, 0x5D, 0x23, 0xDC, 0xA3, 0xAD, 0x96, 0x1C, 0x62, 0xF3, 0x56, 0x20, 0x85, 0x52, 0xBB,
    0x9E, 0xD5, 0x29, 0x07, 0x70, 0x96, 0x96, 0x6D, 0x67, 0x0C, 0x35, 0x4E, 0x4A, 0xBC, 0x98, 0x04,
    0xF1, 0x74, 0x6C, 0x08, 0xCA, 0x18, 0x21, 0x7C, 0x32, 0x90, 0x5E, 0x46, 0x2E, 0x36, 0xCE, 0x3B,
    0xE3, 0x9E, 0x77, 0x2C, 0x18, 0x0E, 0x86, 0x03, 0x9B, 0x27, 0x83, 0xA2, 0xEC, 0x07, 0xA2, 0x8F,
    0xB5, 0xC5, 0x5D, 0xF0, 0x6F, 0x4C, 0x52, 0xC9, 0xDE, 0x2B, 0xCB, 0xF6, 0x95, 0x58, 0x17, 0x18,
    0x39, 0x95, 0x49, 0x7C, 0xEA, 0x95, 0x6A, 0xE5, 0x15, 0xD2, 0x26, 0x18, 0x98, 0xFA, 0x05, 0x10,
    0x15, 0x72, 0x8E, 0x5A, 0x8A, 0xAA, 0xC4, 0x2D, 0xAD, 0x33, 0x17, 0x0D, 0x04, 0x50, 0x7A, 0x33,
    0xA8, 0x55, 0x21, 0xAB, 0xDF, 0x1C, 0xBA, 0x64, 0xEC, 0xFB, 0x85, 0x04, 0x58, 0xDB, 0xEF, 0x0A,
    0x8A, 0xEA, 0x71, 0x57, 0x5D, 0x06, 0x0C, 0x7D, 0xB3, 0x97, 0x0F, 0x85, 0xA6, 0xE1, 0xE4, 0xC7,
    0xAB, 0xF5, 0xAE, 0x8C, 0xDB, 0x09, 0x33, 0xD7, 0x1E, 0x8C, 0x94, 0xE0, 0x4A, 0x25, 0x61, 0x9D,
    0xCE, 0xE3, 0xD2, 0x26, 0x1A, 0xD2, 0xEE, 0x6B, 0xF1, 0x2F, 0xFA, 0x06, 0xD9, 0x8A, 0x08, 0x64,
    0xD8, 0x76, 0x02, 0x73, 0x3E, 0xC8, 0x6A, 0x64, 0x52, 0x1F, 0x2B, 0x18, 0x17, 0x7B, 0x20, 0x0C,
    0xBB, 0xE1, 0x17, 0x57, 0x7A, 0x61, 0x5D, 0x6C, 0x77, 0x09, 0x88, 0xC0, 0xBA, 0xD9, 0x46, 0xE2,
    0x08, 0xE2, 0x4F, 0xA0, 0x74, 0xE5, 0xAB, 0x31, 0x43, 0xDB, 0x5B, 0xFC, 0xE0, 0xFD, 0x10, 0x8E,
    0x4B, 0x82, 0xD1, 0x20, 0xA9, 0x3A, 0xD2, 0xCA, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

constexpr int GROUP_GENERATOR = 5;

// SHA-512 over up to three byte strings, in order.
bool sha512_of(const uint8_t* first, std::size_t first_length, const uint8_t* second,
               std::size_t second_length, const uint8_t* third, std::size_t third_length,
               uint8_t digest_out[HASH_BYTES]) {
    mbedtls_sha512_context context;
    mbedtls_sha512_init(&context);
    bool ok = mbedtls_sha512_starts(&context, 0) == 0 &&
              mbedtls_sha512_update(&context, first, first_length) == 0 &&
              mbedtls_sha512_update(&context, second, second_length) == 0 &&
              mbedtls_sha512_update(&context, third, third_length) == 0 &&
              mbedtls_sha512_finish(&context, digest_out) == 0;
    mbedtls_sha512_free(&context);
    return ok;
}

}  // namespace

const char IDENTITY[] = "OBDuck/pake/v1";
static_assert(sizeof(IDENTITY) - 1 == IDENTITY_BYTES, "I is 14 bytes");

const uint8_t* group_prime() {
    return GROUP_PRIME;
}

const char* start_result_name(StartResult result) {
    switch (result) {
        case StartResult::CHALLENGE:
            return "CHALLENGE";
        case StartResult::BAD_PUBLIC_VALUE:
            return "BAD_PUBLIC_VALUE";
        case StartResult::NO_WINDOW:
            return "NO_WINDOW";
        case StartResult::INTERNAL_ERROR:
            return "INTERNAL_ERROR";
    }
    return "?";
}

const char* proof_result_name(ProofResult result) {
    switch (result) {
        case ProofResult::CONFIRMED:
            return "CONFIRMED";
        case ProofResult::WRONG_PROOF:
            return "WRONG_PROOF";
        case ProofResult::NO_ATTEMPT:
            return "NO_ATTEMPT";
        case ProofResult::INTERNAL_ERROR:
            return "INTERNAL_ERROR";
    }
    return "?";
}

bool code_from_draw(uint32_t draw, char code_out[CODE_DIGITS]) {
    if (draw >= CODE_DRAW_LIMIT) {
        return false;
    }
    uint32_t value = draw % 100000000u;
    for (std::size_t index = CODE_DIGITS; index > 0; --index) {
        code_out[index - 1] = static_cast<char>('0' + value % 10u);
        value = value / 10u;
    }
    return true;
}

void draw_code(uint32_t (*draw_u32)(), char code_out[CODE_DIGITS]) {
    while (!code_from_draw(draw_u32(), code_out)) {
    }
}

bool public_value_in_group(const uint8_t* value, std::size_t length) {
    if (value == nullptr || length != GROUP_BYTES) {
        return false;
    }
    uint8_t any_bit = 0;
    for (std::size_t index = 0; index < GROUP_BYTES; ++index) {
        any_bit = static_cast<uint8_t>(any_bit | value[index]);
    }
    // Big-endian and equal length, so byte order is numeric order.
    return any_bit != 0 && std::memcmp(value, GROUP_PRIME, GROUP_BYTES) < 0;
}

bool compute_verifier(const uint8_t* identity, std::size_t identity_length, const uint8_t* password,
                      std::size_t password_length, const uint8_t salt[SALT_BYTES],
                      uint8_t verifier_out[GROUP_BYTES]) {
    static const uint8_t COLON = ':';
    uint8_t inner[HASH_BYTES] = {};
    uint8_t x_bytes[HASH_BYTES] = {};
    bool ok = sha512_of(identity, identity_length, &COLON, 1, password, password_length, inner) &&
              sha512_of(salt, SALT_BYTES, inner, sizeof(inner), nullptr, 0, x_bytes);

    mbedtls_mpi x;
    mbedtls_mpi g;
    mbedtls_mpi n;
    mbedtls_mpi v;
    mbedtls_mpi_init(&x);
    mbedtls_mpi_init(&g);
    mbedtls_mpi_init(&n);
    mbedtls_mpi_init(&v);
    ok = ok && mbedtls_mpi_read_binary(&x, x_bytes, sizeof(x_bytes)) == 0 &&
         mbedtls_mpi_lset(&g, GROUP_GENERATOR) == 0 &&
         mbedtls_mpi_read_binary(&n, GROUP_PRIME, GROUP_BYTES) == 0 &&
         mbedtls_mpi_exp_mod(&v, &g, &x, &n, nullptr) == 0 &&
         mbedtls_mpi_write_binary(&v, verifier_out, GROUP_BYTES) == 0;
    // mbedtls_mpi_free() zeroes the limbs, x's included.
    mbedtls_mpi_free(&x);
    mbedtls_mpi_free(&g);
    mbedtls_mpi_free(&n);
    mbedtls_mpi_free(&v);
    crypto::secure_zero(inner, sizeof(inner));
    crypto::secure_zero(x_bytes, sizeof(x_bytes));
    if (!ok) {
        crypto::secure_zero(verifier_out, GROUP_BYTES);
    }
    return ok;
}

bool compute_m2(const uint8_t a[GROUP_BYTES], const uint8_t m1[PROOF_BYTES],
                const uint8_t session_key[SESSION_KEY_BYTES], uint8_t m2_out[PROOF_BYTES]) {
    return sha512_of(a, GROUP_BYTES, m1, PROOF_BYTES, session_key, SESSION_KEY_BYTES, m2_out);
}

SrpServer::~SrpServer() {
    wipe();
}

bool SrpServer::begin_window(const char code[CODE_DIGITS], const uint8_t salt[SALT_BYTES]) {
    wipe();
    if (!compute_verifier(reinterpret_cast<const uint8_t*>(IDENTITY), IDENTITY_BYTES,
                          reinterpret_cast<const uint8_t*>(code), CODE_DIGITS, salt, verifier_)) {
        return false;
    }
    std::memcpy(salt_, salt, SALT_BYTES);
    has_window_ = true;
    return true;
}

StartResult SrpServer::start_attempt(const uint8_t* a, std::size_t a_length,
                                     uint8_t b_out[GROUP_BYTES]) {
    end_attempt();
    if (!has_window_) {
        return StartResult::NO_WINDOW;
    }
    // Bytes after A are not A (docs/14: bytes after the known fields are ignored); fewer than
    // GROUP_BYTES are an unusable A.
    if (a == nullptr || a_length < GROUP_BYTES || !public_value_in_group(a, GROUP_BYTES)) {
        return StartResult::BAD_PUBLIC_VALUE;
    }

    handle_ = esp_srp_init(ESP_NG_3072);
    if (handle_ == nullptr) {
        return StartResult::INTERNAL_ERROR;
    }
    char* bytes_b = nullptr;
    int length_b = 0;
    if (esp_srp_set_salt_verifier(handle_, reinterpret_cast<const char*>(salt_), SALT_BYTES,
                                  reinterpret_cast<const char*>(verifier_), GROUP_BYTES) != ESP_OK ||
        esp_srp_srv_pubkey_from_salt_verifier(handle_, &bytes_b, &length_b) != ESP_OK ||
        bytes_b == nullptr || length_b <= 0 || static_cast<std::size_t>(length_b) > GROUP_BYTES) {
        end_attempt();
        return StartResult::INTERNAL_ERROR;
    }

    // esp_srp copies A; the copy here only drops the const its signature lacks.
    uint8_t a_copy[GROUP_BYTES];
    std::memcpy(a_copy, a, GROUP_BYTES);
    char* key = nullptr;
    uint16_t key_length = 0;
    const esp_err_t keyed = esp_srp_get_session_key(handle_, reinterpret_cast<char*>(a_copy),
                                                    GROUP_BYTES, &key, &key_length);
    if (keyed != ESP_OK || key == nullptr || key_length != SESSION_KEY_BYTES) {
        end_attempt();
        return StartResult::INTERNAL_ERROR;
    }
    session_key_ = key;

    const std::size_t padding = GROUP_BYTES - static_cast<std::size_t>(length_b);
    std::memset(b_out, 0, padding);
    std::memcpy(b_out + padding, bytes_b, static_cast<std::size_t>(length_b));
    return StartResult::CHALLENGE;
}

ProofResult SrpServer::finish_attempt(const uint8_t m1[PROOF_BYTES], uint8_t m2_out[PROOF_BYTES],
                                      uint8_t session_key_out[SESSION_KEY_BYTES]) {
    if (handle_ == nullptr) {
        return ProofResult::NO_ATTEMPT;
    }
    uint8_t proof[PROOF_BYTES];
    std::memcpy(proof, m1, PROOF_BYTES);
    char identity[IDENTITY_BYTES];
    std::memcpy(identity, IDENTITY, IDENTITY_BYTES);
    char host_proof[PROOF_BYTES] = {};

    const esp_err_t verdict = esp_srp_exchange_proofs(handle_, identity, IDENTITY_BYTES,
                                                      reinterpret_cast<char*>(proof), host_proof);
    ProofResult result = ProofResult::WRONG_PROOF;
    if (verdict == ESP_OK) {
        std::memcpy(m2_out, host_proof, PROOF_BYTES);
        std::memcpy(session_key_out, session_key_, SESSION_KEY_BYTES);
        result = ProofResult::CONFIRMED;
    } else if (verdict == ESP_ERR_NO_MEM) {
        result = ProofResult::INTERNAL_ERROR;
    }
    crypto::secure_zero(host_proof, sizeof(host_proof));
    end_attempt();
    return result;
}

void SrpServer::end_attempt() {
    if (session_key_ != nullptr) {
        crypto::secure_zero(session_key_, SESSION_KEY_BYTES);
        session_key_ = nullptr;
    }
    if (handle_ != nullptr) {
        esp_srp_free(handle_);
        handle_ = nullptr;
    }
}

void SrpServer::wipe() {
    end_attempt();
    crypto::secure_zero(verifier_, sizeof(verifier_));
    crypto::secure_zero(salt_, sizeof(salt_));
    has_window_ = false;
}

}  // namespace srp6a
}  // namespace obduck
