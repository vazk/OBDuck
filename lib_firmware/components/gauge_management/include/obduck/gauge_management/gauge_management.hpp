#pragma once

// A Gauge's end of vector class 11: the Console's management envelope (D-097, D-098).
// Normative: docs/14-wire-format.md section "V1 end-to-end envelopes - frozen", Class 11. The
// envelope, its gate and the challenges are e2e_envelope's; this is what a Gauge does with a
// management envelope once it is for this Gauge.
//
// KEYS. Two, from the Gauge's own device_management_root by D-044-style HKDF, one per
// direction (derive_management_keys). A key of another Gauge opens nothing here, and the
// Bridge, which relays the envelope, holds no device_management_root.
//
// A ManagementChallengeRequest draws a one-use ManagementChallenge bound to the Gauge's
// boot_nonce: a Gauge draws one at every boot and uses it as a management-command target only,
// on no other plane. A ManagementRequest, once its envelope opens, is checked in this order,
// every answer sealed:
//
//   1. challenge_id outstanding                        WRONG_STATE  CHALLENGE_UNKNOWN
//      consumed from here, whatever the outcome
//   2. boot_nonce the Gauge's current one              WRONG_STATE  NONE
//   3. uptime at most the challenge's expiry           WRONG_STATE  CHALLENGE_EXPIRED
//   4. the transaction the Gauge last applied, with next_revision its active revision:
//                                                      OK  NONE  with already_applied
//   5. current_revision the active revision            WRONG_STATE  REVISION_CONFLICT
//      next_revision above it                          WRONG_STATE  ROLLBACK_REVISION
//   6. a partial configuration (no manager peer)       WRONG_STATE  BASE_CONFIGURATION_MISMATCH
//      whose manifest SHA-256 is base_configuration_sha256
//   7. transaction_id 16 nonzero bytes, an op set      INVALID_ARGUMENT MALFORMED_PAYLOAD
//      the peer: a nonzero 16-byte ID not the Gauge's, INVALID_ARGUMENT BUNDLE_CONTENT_INVALID
//      a unicast nonzero MAC, address 0x01, a nonzero root
//   8. the manager peer is installed and activated at next_revision, OK; the Gauge then joins
//
// As on USB, every OK carries detail NONE, and already_applied says what kind of OK it was
// (D-090 part 3, D-098). A body that does not decode is INVALID_ARGUMENT / MALFORMED_PAYLOAD,
// sealed, and consumes nothing.
//
// THE MODEL. The Gauge's configuration - its active revision, the partial configuration's
// manifest SHA-256, the manager peer and the transaction last applied - lives in this object
// as ManagementState, set by the caller and changed by step 8. boot() clears the challenges
// and keeps the configuration, which is what persists. Writing the inactive slot, verifying
// it, activating it and starting the join are the firmware's (Phase C); so is keeping the
// last applied transaction across a restart, which the owner has still to decide (D-098's
// follow-up in rollout/execution/05-v1-handoff.md).
//
// No allocation. The decoded request, the answer's message and the body scratch live in this
// object.

#include "obduck/crypto/crypto.hpp"
#include "obduck/e2e_envelope/challenges.hpp"
#include "obduck/e2e_envelope/envelope.hpp"

#include "admin.pb.h"
#include "control.pb.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_management {

using e2e_envelope::Id;
using e2e_envelope::RootKey;

// Exact case-sensitive ASCII labels, each used with one 0x00 delimiter.
extern const char MANAGEMENT_SALT_LABEL[];
extern const char MANAGEMENT_C2D_LABEL[];
extern const char MANAGEMENT_D2C_LABEL[];

struct ManagementKeys {
    crypto::AeadKey console_to_device = {};
    crypto::AeadKey device_to_console = {};

    void wipe();
};

// docs/14's Keys: mgmt_salt from project_id and the Gauge's device_id, then the two expands.
bool derive_management_keys(const RootKey& device_management_root, const Id& project_id,
                            const Id& device_id, ManagementKeys& keys_out);

// The Hub's logical address (D-084), the only one a manager peer may have.
constexpr uint32_t HUB_LOGICAL_ADDRESS = 0x01;

constexpr std::size_t MAC_BYTES = 6;
constexpr std::size_t SHA256_BYTES = 32;

struct ManagerPeer {
    Id hub_device_id = {};
    std::array<uint8_t, MAC_BYTES> hub_mac = {};
    uint32_t hub_logical_address = 0;
    RootKey a_to_c_pair_root = {};
};

// What the Gauge's active configuration says, as far as management needs it.
struct ManagementState {
    uint32_t active_revision = 0;
    // The manifest SHA-256 of the active configuration. A partial one - no manager peer - is
    // the base an InstallManagerPeer patches.
    std::array<uint8_t, SHA256_BYTES> configuration_sha256 = {};
    bool has_manager_peer = false;
    ManagerPeer manager_peer;
    // The transaction that last changed the configuration, for step 4.
    bool has_applied_transaction = false;
    Id applied_transaction_id = {};
};

struct GaugeManagementCounters {
    uint32_t envelopes = 0;
    uint32_t refused_before_open = 0;
    uint32_t challenges_issued = 0;
    uint32_t challenges_dropped = 0;
    uint32_t results = 0;
    uint32_t peers_installed = 0;
    // A random draw failed, or an answer would not encode or seal: nothing was sent.
    uint32_t unanswered = 0;
};

class GaugeManagement {
public:
    // `nonces` draws every answer's envelope nonce and `challenge_ids` every challenge ID; on
    // the device both are the hardware RNG. `keys` is copied.
    GaugeManagement(const Id& project_id, const Id& device_id, const ManagementKeys& keys,
                    e2e_envelope::RandomSource& nonces,
                    e2e_envelope::RandomSource& challenge_ids);
    ~GaugeManagement();

    GaugeManagement(const GaugeManagement& other) = delete;
    GaugeManagement& operator=(const GaugeManagement& other) = delete;

    // The active configuration, as the Gauge read it at boot.
    void set_state(const ManagementState& state);

    // A new boot: the challenges are gone. False for an all-zero nonce, which leaves the Gauge
    // with no boot identity: it then issues no challenge.
    bool boot(const e2e_envelope::BootNonce& boot_nonce);

    // One envelope, as it arrived, at the Gauge's uptime `now_us`.
    void receive(const uint8_t* envelope, std::size_t length, uint64_t now_us,
                 e2e_envelope::Answer& answer_out);

    const ManagementState& state() const {
        return state_;
    }

    const GaugeManagementCounters& counters() const {
        return counters_;
    }

private:
    static bool serves(uint8_t purpose, uint8_t kind);

    void answer_challenge(uint64_t now_us, e2e_envelope::Answer& answer_out);
    void answer_request(const uint8_t* body, std::size_t length, uint64_t now_us,
                        e2e_envelope::Answer& answer_out);
    e2e_envelope::Outcome check_request(const obduck_admin_ManagementRequest& request,
                                        uint64_t now_us, bool& already_applied_out);
    void result(const obduck_admin_ManagementRequest* request,
                const e2e_envelope::Outcome& outcome, bool already_applied,
                e2e_envelope::Answer& answer_out);

    Id project_id_;
    Id device_id_;
    ManagementKeys keys_;
    e2e_envelope::RandomSource& nonces_;
    e2e_envelope::ChallengeTable challenges_;
    bool has_boot_nonce_ = false;
    e2e_envelope::BootNonce boot_nonce_ = {};
    ManagementState state_;
    GaugeManagementCounters counters_;

    // One envelope at a time.
    uint8_t body_[e2e_envelope::MAX_BODY_BYTES] = {};
    uint8_t scratch_[e2e_envelope::MAX_BODY_BYTES] = {};
    obduck_admin_ManagementRequest request_ = obduck_admin_ManagementRequest_init_zero;
    union Outgoing {
        obduck_admin_ManagementChallenge challenge;
        obduck_admin_ManagementResult result;
    } outgoing_ = {};
};

}  // namespace gauge_management
}  // namespace obduck
