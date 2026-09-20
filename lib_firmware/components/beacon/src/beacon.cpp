#include "obduck/beacon/beacon.hpp"

#include <cstring>

namespace obduck {
namespace beacon {
namespace {

void store_u16(uint8_t* out, uint16_t value) {
    out[0] = static_cast<uint8_t>(value);
    out[1] = static_cast<uint8_t>(value >> 8);
}

void store_u32(uint8_t* out, uint32_t value) {
    out[0] = static_cast<uint8_t>(value);
    out[1] = static_cast<uint8_t>(value >> 8);
    out[2] = static_cast<uint8_t>(value >> 16);
    out[3] = static_cast<uint8_t>(value >> 24);
}

uint16_t load_u16(const uint8_t* data) {
    return static_cast<uint16_t>(static_cast<uint16_t>(data[0]) |
                                 (static_cast<uint16_t>(data[1]) << 8));
}

uint32_t load_u32(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

bool equal_bytes(const uint8_t* left, const uint8_t* right, std::size_t length) {
    return std::memcmp(left, right, length) == 0;
}

}  // namespace

const char* decode_status_name(DecodeStatus status) {
    switch (status) {
        case DecodeStatus::OK:
            return "OK";
        case DecodeStatus::TOO_SHORT:
            return "TOO_SHORT";
        case DecodeStatus::WRONG_KIND:
            return "WRONG_KIND";
    }
    return "UNKNOWN";
}

const char* project_beacon_verdict_name(ProjectBeaconVerdict verdict) {
    switch (verdict) {
        case ProjectBeaconVerdict::CANDIDATE_HUB:
            return "CANDIDATE_HUB";
        case ProjectBeaconVerdict::FOREIGN_PROJECT:
            return "FOREIGN_PROJECT";
        case ProjectBeaconVerdict::NOT_THE_PROVISIONED_HUB:
            return "NOT_THE_PROVISIONED_HUB";
        case ProjectBeaconVerdict::STALE_REVISION:
            return "STALE_REVISION";
        case ProjectBeaconVerdict::OUT_OF_SYNC:
            return "OUT_OF_SYNC";
        case ProjectBeaconVerdict::WRONG_CHANNEL:
            return "WRONG_CHANNEL";
    }
    return "UNKNOWN";
}

const char* peer_binding_action_name(PeerBindingAction action) {
    switch (action) {
        case PeerBindingAction::IGNORE:
            return "IGNORE";
        case PeerBindingAction::INSTALL_CANDIDATE:
            return "INSTALL_CANDIDATE";
        case PeerBindingAction::KEEP_VERIFIED_PEER:
            return "KEEP_VERIFIED_PEER";
    }
    return "UNKNOWN";
}

uint8_t beacon_kind(const uint8_t* body, std::size_t length) {
    if (body == nullptr || length == 0) {
        return 0;
    }
    return body[0];
}

bool encode_project_beacon(const ProjectBeacon& beacon, uint8_t* out, std::size_t capacity,
                           std::size_t& length_out) {
    length_out = 0;
    if (out == nullptr || capacity < PROJECT_BEACON_BYTES) {
        return false;
    }

    out[0] = KIND_PROJECT_BEACON;
    out[1] = beacon.flags;
    store_u16(out + 2, beacon.reserved_u16);
    std::memcpy(out + 4, beacon.project_id.data(), PROJECT_ID_BYTES);
    std::memcpy(out + 20, beacon.hub_device_id.data(), DEVICE_ID_BYTES);
    store_u32(out + 36, beacon.project_revision);
    std::memcpy(out + 40, beacon.signal_dictionary_sha256.data(), DICTIONARY_HASH_BYTES);
    out[72] = beacon.espnow_channel;
    std::memcpy(out + 73, beacon.reserved_3.data(), beacon.reserved_3.size());

    length_out = PROJECT_BEACON_BYTES;
    return true;
}

DecodeStatus decode_project_beacon(const uint8_t* body, std::size_t length,
                                   ProjectBeacon& beacon_out) {
    beacon_out = ProjectBeacon();

    if (body == nullptr || length < PROJECT_BEACON_BYTES) {
        return DecodeStatus::TOO_SHORT;
    }
    if (body[0] != KIND_PROJECT_BEACON) {
        return DecodeStatus::WRONG_KIND;
    }

    beacon_out.flags = body[1];
    beacon_out.reserved_u16 = load_u16(body + 2);
    std::memcpy(beacon_out.project_id.data(), body + 4, PROJECT_ID_BYTES);
    std::memcpy(beacon_out.hub_device_id.data(), body + 20, DEVICE_ID_BYTES);
    beacon_out.project_revision = load_u32(body + 36);
    std::memcpy(beacon_out.signal_dictionary_sha256.data(), body + 40, DICTIONARY_HASH_BYTES);
    beacon_out.espnow_channel = body[72];
    std::memcpy(beacon_out.reserved_3.data(), body + 73, beacon_out.reserved_3.size());

    // Reserved fields are carried, never acted on. A future minor may define them, and a
    // current receiver must decode the beacon normally rather than reject it.
    return DecodeStatus::OK;
}

bool encode_status_beacon(const StatusBeacon& beacon, uint8_t* out, std::size_t capacity,
                          std::size_t& length_out) {
    length_out = 0;
    if (out == nullptr || capacity < STATUS_BEACON_BYTES) {
        return false;
    }

    out[0] = KIND_STATUS_BEACON;
    out[1] = beacon.can_mode;
    store_u16(out + 2, beacon.status_flags);
    store_u32(out + 4, beacon.project_revision);
    store_u32(out + 8, beacon.state_revision);
    std::memcpy(out + 12, beacon.boot_nonce.data(), BOOT_NONCE_BYTES);
    store_u16(out + 28, beacon.last_error);
    store_u16(out + 30, beacon.reserved_u16);

    length_out = STATUS_BEACON_BYTES;
    return true;
}

DecodeStatus decode_status_beacon(const uint8_t* body, std::size_t length,
                                  StatusBeacon& beacon_out) {
    beacon_out = StatusBeacon();

    if (body == nullptr || length < STATUS_BEACON_BYTES) {
        return DecodeStatus::TOO_SHORT;
    }
    if (body[0] != KIND_STATUS_BEACON) {
        return DecodeStatus::WRONG_KIND;
    }

    beacon_out.can_mode = body[1];
    beacon_out.status_flags = load_u16(body + 2);
    beacon_out.project_revision = load_u32(body + 4);
    beacon_out.state_revision = load_u32(body + 8);
    std::memcpy(beacon_out.boot_nonce.data(), body + 12, BOOT_NONCE_BYTES);
    beacon_out.last_error = load_u16(body + 28);
    beacon_out.reserved_u16 = load_u16(body + 30);

    return DecodeStatus::OK;
}

ProjectBeaconVerdict evaluate_project_beacon(const ProjectExpectation& expectation,
                                             const ProjectBeacon& beacon) {
    // "After authentication it requires exact project and provisioned Hub IDs."
    if (!equal_bytes(beacon.project_id.data(), expectation.project_id.data(), PROJECT_ID_BYTES)) {
        return ProjectBeaconVerdict::FOREIGN_PROJECT;
    }
    if (!equal_bytes(beacon.hub_device_id.data(), expectation.hub_device_id.data(),
                     DEVICE_ID_BYTES)) {
        return ProjectBeaconVerdict::NOT_THE_PROVISIONED_HUB;
    }

    // "A lower revision is stale and dropped."
    if (beacon.project_revision < expectation.project_revision) {
        return ProjectBeaconVerdict::STALE_REVISION;
    }

    // "A higher revision or unexpected dictionary hash marks the Gauge out of sync and
    // requests reprovisioning rather than rendering data under the wrong contract."
    if (beacon.project_revision > expectation.project_revision) {
        return ProjectBeaconVerdict::OUT_OF_SYNC;
    }
    if (!equal_bytes(beacon.signal_dictionary_sha256.data(),
                     expectation.signal_dictionary_sha256.data(), DICTIONARY_HASH_BYTES)) {
        return ProjectBeaconVerdict::OUT_OF_SYNC;
    }

    // The channel is a sanity check - "receiver is already on this channel" - so it is
    // evaluated last and never substitutes for the identity checks above.
    if (beacon.espnow_channel != expectation.espnow_channel) {
        return ProjectBeaconVerdict::WRONG_CHANNEL;
    }

    return ProjectBeaconVerdict::CANDIDATE_HUB;
}

PeerBindingAction HubPeerBinding::observe_candidate(const link::Address& observed_mac) {
    if (has_verified_ && observed_mac == verified_mac_) {
        // Already proven. Nothing about a group-authenticated beacon changes that.
        return PeerBindingAction::IGNORE;
    }

    has_candidate_ = true;
    candidate_mac_ = observed_mac;

    if (has_verified_) {
        // "A pending candidate never evicts an already verified peer before that proof."
        // Any enrolled device holding the group key could send this beacon.
        return PeerBindingAction::KEEP_VERIFIED_PEER;
    }
    return PeerBindingAction::INSTALL_CANDIDATE;
}

bool HubPeerBinding::confirm_with_pairwise_proof(const link::Address& proved_mac) {
    const bool changed = !has_verified_ || !(verified_mac_ == proved_mac);

    has_verified_ = true;
    verified_mac_ = proved_mac;

    if (has_candidate_ && candidate_mac_ == proved_mac) {
        has_candidate_ = false;
        candidate_mac_ = link::Address();
    }
    return changed;
}

void HubPeerBinding::clear() {
    has_verified_ = false;
    has_candidate_ = false;
    verified_mac_ = link::Address();
    candidate_mac_ = link::Address();
}

void BeaconScheduler::on_project_active(uint64_t now_ms) {
    project_active_ = true;
    project_due_now_ = true;
    next_project_ms_ = now_ms;
}

void BeaconScheduler::on_boot_identity_ready(uint64_t now_ms) {
    status_active_ = true;
    status_due_now_ = true;
    next_status_ms_ = now_ms;
}

bool BeaconScheduler::immediate_budget_available(uint64_t now_ms) const {
    if (immediate_count_ < STATUS_IMMEDIATE_MAX_PER_SECOND) {
        return true;
    }

    // The ring holds the last five immediate sends. The oldest one is the constraint: if it
    // is still inside the one-second window, the budget is spent.
    uint64_t oldest = immediate_times_ms_[0];
    for (std::size_t index = 1; index < STATUS_IMMEDIATE_MAX_PER_SECOND; index = index + 1) {
        if (immediate_times_ms_[index] < oldest) {
            oldest = immediate_times_ms_[index];
        }
    }
    return (now_ms - oldest) >= STATUS_IMMEDIATE_WINDOW_MS;
}

void BeaconScheduler::record_immediate(uint64_t now_ms) {
    immediate_times_ms_[immediate_next_slot_] = now_ms;
    immediate_next_slot_ = (immediate_next_slot_ + 1) % STATUS_IMMEDIATE_MAX_PER_SECOND;
    if (immediate_count_ < STATUS_IMMEDIATE_MAX_PER_SECOND) {
        immediate_count_ = immediate_count_ + 1;
    }
}

void BeaconScheduler::on_state_change(uint64_t now_ms) {
    if (!status_active_) {
        return;
    }
    (void)now_ms;
    // Requested here, granted or refused in due_status_beacon() where the budget is known.
    // A refused immediate beacon is not queued: the next periodic one carries the state
    // anyway, and queueing them would defeat the rate limit.
    status_immediate_pending_ = true;
}

void BeaconScheduler::stop() {
    project_active_ = false;
    status_active_ = false;
    project_due_now_ = false;
    status_due_now_ = false;
    status_immediate_pending_ = false;
}

bool BeaconScheduler::due_project_beacon(uint64_t now_ms) {
    if (!project_active_) {
        return false;
    }

    if (project_due_now_) {
        project_due_now_ = false;
        next_project_ms_ = now_ms + BEACON_PERIOD_MS;
        return true;
    }
    if (now_ms >= next_project_ms_) {
        next_project_ms_ = now_ms + BEACON_PERIOD_MS;
        return true;
    }
    return false;
}

bool BeaconScheduler::due_status_beacon(uint64_t now_ms) {
    if (!status_active_) {
        return false;
    }

    if (status_due_now_) {
        status_due_now_ = false;
        status_immediate_pending_ = false;
        next_status_ms_ = now_ms + BEACON_PERIOD_MS;
        return true;
    }

    if (now_ms >= next_status_ms_) {
        // A periodic beacon satisfies any pending state change and does not spend the
        // immediate budget.
        status_immediate_pending_ = false;
        next_status_ms_ = now_ms + BEACON_PERIOD_MS;
        return true;
    }

    if (status_immediate_pending_ && immediate_budget_available(now_ms)) {
        status_immediate_pending_ = false;
        record_immediate(now_ms);
        return true;
    }

    return false;
}

}  // namespace beacon
}  // namespace obduck
