#pragma once

// OBDuck's SRP6a server around the vendored ESP-IDF esp_srp.c: device C's side of the V1
// provisioning PAKE (D-096). Normative: docs/14-wire-format.md § "V1 provisioning bootstrap -
// frozen", subsection "SRP6a, matching ESP-IDF v5.5.5 esp_srp.c byte for byte".
//
// What this wrapper adds to esp_srp.c, each a rule of that section:
//
//   * Its own salt and verifier. C computes x = H(salt || H(I || ":" || P)) and v = g^x mod N
//     here, once per window, and hands them to esp_srp_set_salt_verifier(). It never calls
//     esp_srp_gen_salt_verifier() or esp_srp_srv_pubkey(), which return a 15-byte salt about
//     one time in 256 while announcing 16: a heap over-read and a correct code refused. The
//     salt is always 16 bytes and always used as bytes.
//   * The A range check. An A that is not exactly 384 bytes, or not in [1, N - 1], is refused
//     before esp_srp.c sees it, so it draws no b.
//   * B on the wire is 384 bytes, left-padded; esp_srp keeps its minimal form, which is what
//     M1 hashes.
//   * One esp_srp handle per attempt. esp_srp_get_session_key() allocates without freeing what
//     an earlier call left, so a handle is never reused; a new PAKE_START discards the old one.
//   * Wiping. The session key esp_srp allocates is zeroed before esp_srp_free() releases it,
//     and the verifier and every intermediate this file holds are zeroed when dropped.
//     esp_srp's own big numbers (b, v, A, S) are mbedtls_mpi, which mbedtls_mpi_free() zeroes.
//     One copy is out of reach: esp_srp_get_session_key() frees its minimal-length S bytes
//     without zeroing them, and the copy is vendored unmodified.
//
// Every buffer crosses into esp_srp.c as bytes; nothing is reinterpreted as a wider type, so
// the misaligned access protocomm's security2.c makes cannot arise here.
//
// The code itself is the UI's: this object takes it once, derives the verifier, and keeps only
// the salt and verifier. Not thread-safe; one window at a time. No method allocates except
// through esp_srp.c and mbedTLS's bignum.

#include <cstddef>
#include <cstdint>

struct esp_srp_handle;

namespace obduck {
namespace srp6a {

constexpr std::size_t GROUP_BYTES = 384;       // RFC 5054's 3072-bit group: N, A, B
constexpr std::size_t SALT_BYTES = 16;
constexpr std::size_t CODE_DIGITS = 8;
constexpr std::size_t PROOF_BYTES = 64;        // M1 and M2, SHA-512
constexpr std::size_t SESSION_KEY_BYTES = 64;  // K = H(S_min)

// The draw is redrawn while it is at least this (docs/14 § SRP6a, P).
constexpr uint32_t CODE_DRAW_LIMIT = 4200000000u;

// I, fixed and never transmitted: ASCII "OBDuck/pake/v1", 14 bytes, no terminator on the wire.
extern const char IDENTITY[];
constexpr std::size_t IDENTITY_BYTES = 14;

// RFC 5054 Appendix A's 3072-bit prime, big-endian, GROUP_BYTES long.
const uint8_t* group_prime();

// docs/14's code rule for one u32: false when `draw` is at least CODE_DRAW_LIMIT and must be
// drawn again; otherwise the eight digits of draw mod 10^8, leading zeros kept, as ASCII.
bool code_from_draw(uint32_t draw, char code_out[CODE_DIGITS]);

// Draws until code_from_draw() takes one. `draw_u32` is the CSPRNG: esp_random() on the device.
void draw_code(uint32_t (*draw_u32)(), char code_out[CODE_DIGITS]);

// True when `value` is exactly GROUP_BYTES long and, read big-endian, in [1, N - 1].
bool public_value_in_group(const uint8_t* value, std::size_t length);

// v = g^x mod N with x = H(salt || H(identity || ":" || password)), written left-padded to
// GROUP_BYTES. The general form, so a test can anchor it on ESP-IDF's published `wifiprov`
// verifier; SrpServer calls it with IDENTITY and the code. False only on allocation failure.
bool compute_verifier(const uint8_t* identity, std::size_t identity_length, const uint8_t* password,
                      std::size_t password_length, const uint8_t salt[SALT_BYTES],
                      uint8_t verifier_out[GROUP_BYTES]);

// M2 = H(A || M1 || K), A at its 384 bytes: what a requester expects C's PAKE_CONFIRM to carry,
// computed from its own values. False only if SHA-512 fails.
bool compute_m2(const uint8_t a[GROUP_BYTES], const uint8_t m1[PROOF_BYTES],
                const uint8_t session_key[SESSION_KEY_BYTES], uint8_t m2_out[PROOF_BYTES]);

enum class StartResult : uint8_t {
    CHALLENGE = 0,         // B is written; an attempt is open
    BAD_PUBLIC_VALUE = 1,  // A refused before esp_srp.c saw it; no b drawn
    NO_WINDOW = 2,         // begin_window() has not succeeded
    INTERNAL_ERROR = 3     // esp_srp.c failed: allocation, or u = 0
};

enum class ProofResult : uint8_t {
    CONFIRMED = 0,      // M1 verified: M2 and K are written
    WRONG_PROOF = 1,    // M1 did not verify
    NO_ATTEMPT = 2,     // no attempt is open
    INTERNAL_ERROR = 3  // esp_srp.c failed to allocate
};

const char* start_result_name(StartResult result);
const char* proof_result_name(ProofResult result);

class SrpServer {
public:
    SrpServer() = default;
    ~SrpServer();

    SrpServer(const SrpServer& other) = delete;
    SrpServer& operator=(const SrpServer& other) = delete;

    // Derives this window's verifier from the code and salt. The caller keeps and erases the
    // code. Replaces any earlier window, which it wipes first.
    bool begin_window(const char code[CODE_DIGITS], const uint8_t salt[SALT_BYTES]);

    bool has_window() const {
        return has_window_;
    }

    bool attempt_open() const {
        return handle_ != nullptr;
    }

    const uint8_t* salt() const {
        return salt_;
    }

    // One PAKE_START's A (the bytes after `suite`; bytes past GROUP_BYTES are not part of A).
    // Discards an open attempt first, then refuses an unusable A, then draws b in esp_srp.c,
    // computes B and the session key, and writes B left-padded to GROUP_BYTES.
    StartResult start_attempt(const uint8_t* a, std::size_t a_length, uint8_t b_out[GROUP_BYTES]);

    // The Console's M1. Ends the attempt whatever the outcome. `m1` holds PROOF_BYTES; a
    // shorter proof is the caller's to refuse as a failed one without calling this.
    ProofResult finish_attempt(const uint8_t m1[PROOF_BYTES], uint8_t m2_out[PROOF_BYTES],
                               uint8_t session_key_out[SESSION_KEY_BYTES]);

    // Ends the open attempt, if any, wiping its session key.
    void end_attempt();

    // Ends the attempt and erases the salt and verifier.
    void wipe();

private:
    bool has_window_ = false;
    uint8_t salt_[SALT_BYTES] = {};
    uint8_t verifier_[GROUP_BYTES] = {};
    esp_srp_handle* handle_ = nullptr;
    char* session_key_ = nullptr;  // owned by handle_
};

}  // namespace srp6a
}  // namespace obduck
