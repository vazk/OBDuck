// The Hub's simulated RT publication. See rt_publisher.hpp for what it is and is not.

#include "obduck/rt_publisher/rt_publisher.hpp"

#include <cmath>

namespace obduck {
namespace rt_publisher {
namespace {

constexpr float MAX_RATE_HZ = 1000.0f;

// The anonymous waveform: a 0..100 sweep whose period grows with the slot index, so
// neighbouring signals visibly move at different speeds. Not a vehicle's numbers.
constexpr uint32_t BASE_PERIOD_MS = 2000;
constexpr uint32_t PERIOD_STEP_MS = 700;
constexpr double PI = 3.14159265358979323846;

// One below the RT stale sentinel: a group this late is very late, not "unknown".
constexpr uint64_t MAX_AGE_MS = 0xFFFEu;

uint32_t slot_period_ms(uint8_t slot) {
    return BASE_PERIOD_MS + PERIOD_STEP_MS * slot;
}

}  // namespace

bool plan_is_valid(const TopicPlan& plan) {
    if (plan.group_count == 0 || plan.group_count > MAX_GROUPS) {
        return false;
    }
    uint16_t seen = 0;
    for (std::size_t index = 0; index < plan.group_count; index = index + 1) {
        const GroupPlan& group = plan.groups[index];
        if (group.members == 0 || group.period_ms == 0 || (group.members & seen) != 0) {
            return false;
        }
        seen = static_cast<uint16_t>(seen | group.members);
    }
    return true;
}

uint32_t period_for_rate(float rate_hz) {
    // Written so a NaN fails the comparison and lands here too.
    if (!(rate_hz > 0.0f && rate_hz <= MAX_RATE_HZ)) {
        return 0;
    }
    const float period = 1000.0f / rate_hz;
    return period < 1.0f ? 1u : static_cast<uint32_t>(std::lround(period));
}

bool hold_active(const HoldSchedule& hold, uint64_t now_ms) {
    if (!hold.enabled || hold.period_ms == 0 || hold.hold_ms == 0) {
        return false;
    }
    if (hold.hold_ms >= hold.period_ms) {
        return true;
    }
    return (now_ms % hold.period_ms) >= (hold.period_ms - hold.hold_ms);
}

bool SimulatedTopic::attach(const TopicPlan& plan) {
    attached_ = false;
    started_ = false;
    if (!plan_is_valid(plan)) {
        return false;
    }
    plan_ = plan;
    attached_ = true;
    return true;
}

std::size_t SimulatedTopic::sample(uint64_t now_ms, wire::RtGroup* out, std::size_t capacity) {
    if (!attached_ || out == nullptr) {
        return 0;
    }
    if (!started_) {
        for (std::size_t index = 0; index < plan_.group_count; index = index + 1) {
            next_due_ms_[index] = now_ms;
        }
        started_ = true;
    }

    std::size_t written = 0;
    for (std::size_t index = 0; index < plan_.group_count; index = index + 1) {
        if (now_ms < next_due_ms_[index]) {
            continue;
        }
        // The latest instant this group fell due at or before now: a late call catches up
        // rather than emitting a burst of old acquisitions.
        const GroupPlan& group = plan_.groups[index];
        const uint64_t behind = now_ms - next_due_ms_[index];
        const uint64_t acquired_ms = next_due_ms_[index] + (behind / group.period_ms) * group.period_ms;
        next_due_ms_[index] = acquired_ms + group.period_ms;

        if (hold_.enabled && hold_.group == index && hold_active(hold_, now_ms)) {
            continue;
        }
        if (written == capacity) {
            continue;
        }
        wire::RtGroup& emitted = out[written];
        emitted = wire::RtGroup();
        const uint64_t age = now_ms - acquired_ms;
        emitted.age_ms = static_cast<uint16_t>(age > MAX_AGE_MS ? MAX_AGE_MS : age);
        emitted.present = group.members;
        for (uint8_t slot = 0; slot < wire::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
            if ((group.members & (1u << slot)) != 0) {
                emitted.values[slot] = value_for_slot(slot, acquired_ms);
            }
        }
        written = written + 1;
    }
    return written;
}

float SimulatedTopic::value_for_slot(uint8_t slot, uint64_t now_ms) const {
    const uint32_t period = slot_period_ms(slot);
    if (attached_ && (plan_.boolean_slots & (1u << slot)) != 0) {
        return ((now_ms / period) % 2u) == 0 ? 0.0f : 1.0f;
    }
    const double phase = static_cast<double>(now_ms % period) / static_cast<double>(period);
    const double value = 50.0 + 50.0 * std::sin(2.0 * PI * phase);
    if (value <= 0.0) {
        return 0.0f;
    }
    if (value >= 100.0) {
        return 100.0f;
    }
    return static_cast<float>(value);
}

HubPublisher::HubPublisher(radio_session::RadioSession& session, SimulatedTopic& source)
    : session_(session), source_(source) {}

bool HubPublisher::start(const HubIdentity& identity, uint64_t now_ms) {
    if (!source_.is_attached()) {
        return false;
    }
    identity_ = identity;
    beacons_.on_project_active(now_ms);
    beacons_.on_boot_identity_ready(now_ms);
    started_ = true;
    return true;
}

void HubPublisher::record(radio_session::SendStatus status) {
    if (status != radio_session::SendStatus::OK) {
        counters_.send_failures = counters_.send_failures + 1;
        counters_.last_failure = status;
    }
}

void HubPublisher::tick(uint64_t now_us) {
    if (!started_) {
        return;
    }
    const uint64_t now_ms = now_us / 1000u;

    if (beacons_.due_project_beacon(now_ms)) {
        beacon::ProjectBeacon body;
        body.project_id = identity_.project_id;
        body.hub_device_id = identity_.hub_device_id;
        body.project_revision = identity_.project_revision;
        body.signal_dictionary_sha256 = identity_.dictionary_sha256;
        body.espnow_channel = identity_.espnow_channel;
        const radio_session::SendStatus status = session_.send_project_beacon(body);
        if (status == radio_session::SendStatus::OK) {
            counters_.project_beacons = counters_.project_beacons + 1;
        }
        record(status);
    }
    if (beacons_.due_status_beacon(now_ms)) {
        beacon::StatusBeacon body;
        // Listen-only, always: nothing in this build changes the CAN mode (D-049: starting
        // RT never enables vehicle-bus transmission).
        body.can_mode = 0;
        body.status_flags = beacon::STATUS_FLAG_STREAMING;
        body.project_revision = identity_.project_revision;
        body.boot_nonce = identity_.boot_nonce;
        const radio_session::SendStatus status = session_.send_status_beacon(body);
        if (status == radio_session::SendStatus::OK) {
            counters_.status_beacons = counters_.status_beacons + 1;
        }
        record(status);
    }

    const std::size_t count = source_.sample(now_ms, groups_, MAX_GROUPS);
    if (count == 0) {
        return;
    }
    wire::RtBodyHeader header;
    header.dict_id = source_.plan().dict_id;
    header.topic_id = source_.plan().topic_id;
    header.t_us = now_us;
    header.group_count = static_cast<uint8_t>(count);
    const radio_session::SendStatus status = session_.send_rt(header, groups_, count);
    if (status == radio_session::SendStatus::OK) {
        counters_.rt_frames = counters_.rt_frames + 1;
        counters_.rt_groups = counters_.rt_groups + static_cast<uint32_t>(count);
    }
    record(status);
}

}  // namespace rt_publisher
}  // namespace obduck
