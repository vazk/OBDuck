#pragma once

// Pair-root key derivation for the MVP/V1 private fleet - D-044, and normative in
// docs/14-wire-format.md section "MVP/V1 private-fleet pairwise key separation - frozen".
//
// Provisioning gives each A/B, A/C or B/C edge one independent 32-byte random pair root.
// That root is never used directly for packets and never reused on another edge. Everything
// an edge needs is derived from it with RFC 5869 HKDF-SHA-256 under independent,
// direction-separated labels:
//
//   ctl(sender, receiver)        32 B  application CTL key, one per direction
//   espnow_lmk                   16 B  native ESP-NOW link master key, shared by the edge
//   join_proof(prover, verifier) 32 B  key-possession proof, one per direction
//
// The rules this header exists to make unbreakable, quoting the specification: never slice
// one large output into these purposes, omit Extract, substitute a zero salt, or use a
// human-readable UUID representation. So the salt is computed here, Extract always runs,
// and the only inputs are raw 16-byte IDs.
//
// The byte-exact known-answer vector is schema/testvectors/pair_root_kdf_v1.json. It was
// independently recomputed from the specification and reproduces exactly; if an
// implementation disagrees with it, the implementation is wrong.
//
// No dynamic allocation. Every derivation works in caller storage or on the stack.

#include "obduck/crypto/crypto.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace pair_keys {

constexpr std::size_t PROJECT_ID_BYTES = 16;
constexpr std::size_t DEVICE_ID_BYTES = 16;
constexpr std::size_t PAIR_ROOT_BYTES = 32;
constexpr std::size_t CTL_KEY_BYTES = 32;
constexpr std::size_t ESPNOW_LMK_BYTES = 16;
constexpr std::size_t JOIN_PROOF_BYTES = 32;

using ProjectId = std::array<uint8_t, PROJECT_ID_BYTES>;
using DeviceId = std::array<uint8_t, DEVICE_ID_BYTES>;
using PairRoot = std::array<uint8_t, PAIR_ROOT_BYTES>;
using CtlKey = std::array<uint8_t, CTL_KEY_BYTES>;
using EspnowLmk = std::array<uint8_t, ESPNOW_LMK_BYTES>;
using JoinProofKey = std::array<uint8_t, JOIN_PROOF_BYTES>;

// Exact case-sensitive ASCII label bytes, each followed by one 0x00 delimiter. Exposed so a
// test can assert the strings themselves rather than only the digests they produce.
extern const char SALT_LABEL[];
extern const char CTL_LABEL[];
extern const char ESPNOW_LMK_LABEL[];
extern const char JOIN_PROOF_LABEL[];

enum class DeriveStatus : uint8_t {
    OK = 0,
    // "Equal IDs are invalid." A device cannot pair with itself, and allowing it would make
    // the two directional keys identical, defeating reflection protection.
    EQUAL_DEVICE_IDS = 1,
    // The named sender/receiver (or prover/verifier) is not one of this pair's two devices.
    PEER_NOT_IN_PAIR = 2,
    // The context was never established by begin_pair().
    NOT_ESTABLISHED = 3,
    INTERNAL_ERROR = 4
};

const char* derive_status_name(DeriveStatus status);

// The canonical form of one peer edge: the two device IDs sorted by unsigned lexicographic
// byte order, plus the extracted PRK.
//
// It holds key material. Call wipe() when the edge is torn down.
class PairContext {
public:
    PairContext() = default;
    ~PairContext();

    PairContext(const PairContext& other) = delete;
    PairContext& operator=(const PairContext& other) = delete;

    bool is_established() const {
        return established_;
    }

    const DeviceId& low_id() const {
        return low_id_;
    }

    const DeviceId& high_id() const {
        return high_id_;
    }

    const crypto::Sha256Digest& salt() const {
        return salt_;
    }

    const crypto::Sha256Digest& prk() const {
        return prk_;
    }

    void wipe();

    // Establishes the context. `first` and `second` are given in any order; the context
    // sorts them. Fails when they are equal.
    DeriveStatus begin(const ProjectId& project_id, const DeviceId& first, const DeviceId& second,
                       const PairRoot& pair_root);

private:
    bool established_ = false;
    DeviceId low_id_ = {};
    DeviceId high_id_ = {};
    crypto::Sha256Digest salt_ = {};
    crypto::Sha256Digest prk_ = {};
};

// Unsigned lexicographic byte order, which is what "sorted" means in the specification.
// Returns a negative, zero or positive value like memcmp.
int compare_device_ids(const DeviceId& left, const DeviceId& right);

// ctl(sender, receiver). Directional: the sender-to-receiver key is not the
// receiver-to-sender key, which is what prevents a reflected packet authenticating.
DeriveStatus derive_ctl_key(const PairContext& context, const DeviceId& sender_id,
                            const DeviceId& receiver_id, CtlKey& key_out);

// One 16-byte native ESP-NOW LMK shared by the edge, bound to the canonical ordering so
// both ends derive the same value.
DeriveStatus derive_espnow_lmk(const PairContext& context, EspnowLmk& lmk_out);

// join_proof(prover, verifier). Also directional.
DeriveStatus derive_join_proof_key(const PairContext& context, const DeviceId& prover_id,
                                   const DeviceId& verifier_id, JoinProofKey& key_out);

}  // namespace pair_keys
}  // namespace obduck
