#pragma once

// The envelope keys' derivation, D-044's rules applied to one 32-byte root (docs/14-wire-format.md
// section "V1 end-to-end envelopes - frozen", Keys):
//
//   salt = SHA-256( ASCII(salt_label) || 0x00 || project_id || target_id )
//   prk  = HKDF-Extract-SHA256(salt, root)
//   key  = HKDF-Expand(prk, ASCII(label) || 0x00, 32)      one expand per purpose and direction
//
// hub_admin names the four roster and runtime labels under project_admin_key, gauge_management
// the two management labels under device_management_root. The rules this shape enforces, as
// pair_keys does for the pair root: one expand per key, never a slice of a longer output;
// Extract always runs; the salt is computed here from raw 16-byte IDs and never supplied.
//
// No allocation. A KeyContext holds key material: it wipes itself when it goes.

#include "obduck/crypto/crypto.hpp"
#include "obduck/e2e_envelope/envelope.hpp"

namespace obduck {
namespace e2e_envelope {

class KeyContext {
public:
    KeyContext() = default;
    ~KeyContext();

    KeyContext(const KeyContext& other) = delete;
    KeyContext& operator=(const KeyContext& other) = delete;

    // Computes the salt and runs Extract. `salt_label` is the ASCII label without its 0x00.
    void begin(const char* salt_label, const Id& project_id, const Id& target_id,
               const RootKey& root);

    // One key under `label`, the ASCII label without its 0x00. False when begin() has not run.
    bool expand(const char* label, crypto::AeadKey& key_out) const;

    bool is_established() const {
        return established_;
    }

    const crypto::Sha256Digest& salt() const {
        return salt_;
    }

    const crypto::Sha256Digest& prk() const {
        return prk_;
    }

    void wipe();

private:
    bool established_ = false;
    crypto::Sha256Digest salt_ = {};
    crypto::Sha256Digest prk_ = {};
};

}  // namespace e2e_envelope
}  // namespace obduck
