#pragma once

// The beacon plane - D-046, and normative in docs/14-wire-format.md section "Beacon plane -
// fixed MVP framing".
//
// Beacon packets use plane 0x03, dst 0x00, the normal NetHeader, the sender's common
// epoch/counter sequence, and application ChaCha20-Poly1305 under the project broadcast key.
// They are lossy group-authenticated broadcasts: no ACK, retry, fragmentation, or action
// may be triggered by them, and an enrolled device holding the group key can forge one.
//
// That last sentence is the security semantics of this whole component. A ProjectBeacon
// discovers a CANDIDATE Hub; it is not by itself proof that the sender is the Hub. The
// binding is committed only after a pairwise application-authenticated GetStatus response
// proves possession of the A/C directional key.
//
// The candidate radio MAC is taken from ESP-NOW receive metadata and never from a body
// field. That is why ProjectBeacon below has no MAC member: there is nothing to
// accidentally trust.
//
// Fixed layouts, no allocation, no timers. Cadence is expressed as pure functions of a
// monotonic millisecond clock the caller supplies.

#include "obduck/link/link.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace beacon {

constexpr std::size_t PROJECT_ID_BYTES = 16;
constexpr std::size_t DEVICE_ID_BYTES = 16;
constexpr std::size_t DICTIONARY_HASH_BYTES = 32;
constexpr std::size_t BOOT_NONCE_BYTES = 16;

using ProjectId = std::array<uint8_t, PROJECT_ID_BYTES>;
using DeviceId = std::array<uint8_t, DEVICE_ID_BYTES>;
using DictionaryHash = std::array<uint8_t, DICTIONARY_HASH_BYTES>;
using BootNonce = std::array<uint8_t, BOOT_NONCE_BYTES>;

constexpr uint8_t KIND_PROJECT_BEACON = 0x01;
constexpr uint8_t KIND_STATUS_BEACON = 0x02;

constexpr std::size_t PROJECT_BEACON_BYTES = 76;
constexpr std::size_t STATUS_BEACON_BYTES = 32;

// StatusBeacon status_flags. Bits above these are zero on transmit and ignored on receive.
constexpr uint16_t STATUS_FLAG_STREAMING = 1u << 0;
constexpr uint16_t STATUS_FLAG_LOGGING = 1u << 1;
constexpr uint16_t STATUS_FLAG_STORAGE_FAULT = 1u << 2;
constexpr uint16_t STATUS_FLAG_CONFIGURATION_FAULT = 1u << 3;
constexpr uint16_t STATUS_FLAGS_DEFINED_MASK =
    STATUS_FLAG_STREAMING | STATUS_FLAG_LOGGING | STATUS_FLAG_STORAGE_FAULT |
    STATUS_FLAG_CONFIGURATION_FAULT;

// ProjectBeacon, 76-byte plaintext body.
//
//   Off  Size  Field
//   0    u8    beacon_kind  0x01
//   1    u8    flags        zero in MVP
//   2    u16   reserved     zero on transmit
//   4    16 B  project_id
//   20   16 B  hub_device_id
//   36   u32   project_revision
//   40   32 B  signal_dictionary_sha256
//   72   u8    espnow_channel
//   73   3 B   reserved     zero on transmit
struct ProjectBeacon {
    uint8_t flags = 0;
    uint16_t reserved_u16 = 0;
    ProjectId project_id = {};
    DeviceId hub_device_id = {};
    uint32_t project_revision = 0;
    DictionaryHash signal_dictionary_sha256 = {};
    uint8_t espnow_channel = 0;
    std::array<uint8_t, 3> reserved_3 = {};
};

// StatusBeacon, 32-byte plaintext body.
//
//   Off  Size  Field
//   0    u8    beacon_kind   0x02
//   1    u8    can_mode      modes from 15-can-modes.md
//   2    u16   status_flags
//   4    u32   project_revision
//   8    u32   state_revision
//   12   16 B  boot_nonce
//   28   u16   last_error    stable error-code registry; zero means none
//   30   u16   reserved      zero on transmit
struct StatusBeacon {
    uint8_t can_mode = 0;
    uint16_t status_flags = 0;
    uint32_t project_revision = 0;
    uint32_t state_revision = 0;
    BootNonce boot_nonce = {};
    uint16_t last_error = 0;
    uint16_t reserved_u16 = 0;
};

enum class DecodeStatus : uint8_t {
    OK = 0,
    TOO_SHORT = 1,
    // The first byte is not this body's beacon_kind. Unknown kinds are ignored after
    // successful authentication, so this is a "not for me", not a protocol violation.
    WRONG_KIND = 2
};

const char* decode_status_name(DecodeStatus status);

// Returns the first encrypted byte, or 0 when the body is empty. 0 is not a defined kind.
uint8_t beacon_kind(const uint8_t* body, std::size_t length);

bool encode_project_beacon(const ProjectBeacon& beacon, uint8_t* out, std::size_t capacity,
                           std::size_t& length_out);
DecodeStatus decode_project_beacon(const uint8_t* body, std::size_t length,
                                   ProjectBeacon& beacon_out);

bool encode_status_beacon(const StatusBeacon& beacon, uint8_t* out, std::size_t capacity,
                          std::size_t& length_out);
DecodeStatus decode_status_beacon(const uint8_t* body, std::size_t length,
                                  StatusBeacon& beacon_out);

// What a provisioned Gauge expects to see.
struct ProjectExpectation {
    ProjectId project_id = {};
    DeviceId hub_device_id = {};
    uint32_t project_revision = 0;
    DictionaryHash signal_dictionary_sha256 = {};
    uint8_t espnow_channel = 0;
};

enum class ProjectBeaconVerdict : uint8_t {
    // Expected project, Hub, revision and dictionary. The receiver MAY temporarily install
    // the observed MAC with the derived LMK, pending pairwise GetStatus proof.
    CANDIDATE_HUB = 0,
    // project_id does not match the provisioned project. Drop.
    FOREIGN_PROJECT = 1,
    // Right project, but the sender claims to be a Hub this device was not provisioned
    // with. Drop.
    NOT_THE_PROVISIONED_HUB = 2,
    // Lower revision than the one held. Stale; drop.
    STALE_REVISION = 3,
    // An unexpected dictionary hash. The Gauge is out of sync and must request
    // reprovisioning rather than render data under the wrong contract (invariant 1). A higher
    // revision is not this: it is the same Hub after a roster change, and joins (D-084).
    OUT_OF_SYNC = 4,
    // The announced channel is not the one this device is on. A sanity check, not a
    // security control.
    WRONG_CHANNEL = 5
};

const char* project_beacon_verdict_name(ProjectBeaconVerdict verdict);

ProjectBeaconVerdict evaluate_project_beacon(const ProjectExpectation& expectation,
                                             const ProjectBeacon& beacon);

// What a receiver should do with the MAC that carried a CANDIDATE_HUB beacon.
enum class PeerBindingAction : uint8_t {
    // Nothing to do: the beacon was not a candidate, or the MAC is already the verified
    // peer.
    IGNORE = 0,
    // No verified peer yet. Install this MAC with the derived LMK and try a pairwise
    // GetStatus.
    INSTALL_CANDIDATE = 1,
    // A verified peer already exists and this MAC is different. Remember the candidate but
    // KEEP the verified peer: a pending candidate never evicts a proven one.
    KEEP_VERIFIED_PEER = 2
};

const char* peer_binding_action_name(PeerBindingAction action);

// Tracks which Hub MAC this device is bound to, and which one is merely a candidate.
//
// The MAC always arrives as a parameter sourced from link receive metadata. There is no
// path into this class from a beacon body.
class HubPeerBinding {
public:
    HubPeerBinding() = default;

    PeerBindingAction observe_candidate(const link::Address& observed_mac);

    // The pairwise GetStatus response proved possession of the A/C directional key for this
    // MAC. Only this commits or replaces the binding. Returns true when the binding
    // changed.
    bool confirm_with_pairwise_proof(const link::Address& proved_mac);

    void clear();

    bool has_verified_peer() const {
        return has_verified_;
    }

    const link::Address& verified_mac() const {
        return verified_mac_;
    }

    bool has_candidate() const {
        return has_candidate_;
    }

    const link::Address& candidate_mac() const {
        return candidate_mac_;
    }

private:
    bool has_verified_ = false;
    bool has_candidate_ = false;
    link::Address verified_mac_ = {};
    link::Address candidate_mac_ = {};
};

// Cadence.
//
// ProjectBeacon: once immediately after enabling ESP-NOW or activating a project revision,
// then every 1000 ms while the project is active, including while RT streaming is stopped.
//
// StatusBeacon: once immediately after boot identity is ready, every 1000 ms, and once
// after a visible state change, rate-limited to at most five immediate beacons per second.
constexpr uint32_t BEACON_PERIOD_MS = 1000;
constexpr std::size_t STATUS_IMMEDIATE_MAX_PER_SECOND = 5;
constexpr uint32_t STATUS_IMMEDIATE_WINDOW_MS = 1000;

// Milliseconds are 64-bit on purpose: a 32-bit millisecond clock wraps after 49.7 days, and
// docs/14-wire-format.md already widened the frame timestamp for exactly this reason.
class BeaconScheduler {
public:
    BeaconScheduler() = default;

    // ESP-NOW was enabled, or a project revision was activated. Sends one immediately.
    void on_project_active(uint64_t now_ms);

    // The command-target boot identity is ready. Sends one status beacon immediately.
    void on_boot_identity_ready(uint64_t now_ms);

    // A visible state change happened. Requests one immediate status beacon, subject to the
    // rate limit.
    void on_state_change(uint64_t now_ms);

    void stop();

    // Both return true at most once per due instant and record the send.
    bool due_project_beacon(uint64_t now_ms);
    bool due_status_beacon(uint64_t now_ms);

    bool is_active() const {
        return project_active_ || status_active_;
    }

private:
    bool immediate_budget_available(uint64_t now_ms) const;
    void record_immediate(uint64_t now_ms);

    bool project_active_ = false;
    bool status_active_ = false;
    bool project_due_now_ = false;
    bool status_due_now_ = false;
    bool status_immediate_pending_ = false;
    uint64_t next_project_ms_ = 0;
    uint64_t next_status_ms_ = 0;
    uint64_t immediate_times_ms_[STATUS_IMMEDIATE_MAX_PER_SECOND] = {};
    std::size_t immediate_count_ = 0;
    std::size_t immediate_next_slot_ = 0;
};

}  // namespace beacon
}  // namespace obduck
