// The Hub's own RT as the Console's TelemetryEvent. See telemetry_view.hpp.

#include "obduck/hub_runtime/telemetry_view.hpp"

#include <cmath>

namespace obduck {
namespace hub_runtime {
namespace {

// The RT stale sentinel, and one below it: a group this old is very old, not unknown.
constexpr uint16_t AGE_UNKNOWN_MS = wire::RT_AGE_STALE_UNKNOWN;
constexpr uint64_t AGE_SATURATED_MS = wire::RT_AGE_STALE_UNKNOWN - 1u;

constexpr uint64_t MICROSECONDS_PER_SECOND = 1000000u;
constexpr uint64_t MICROSECONDS_PER_MILLISECOND = 1000u;

bool slot_is_active(const TelemetryLayout& layout, std::size_t slot) {
    return (layout.active_slots & (1u << slot)) != 0;
}

}  // namespace

bool layout_is_valid(const TelemetryLayout& layout) {
    if (layout.group_count == 0 || layout.group_count > MAX_GROUPS || layout.active_slots == 0) {
        return false;
    }
    for (std::size_t slot = 0; slot < MAX_SLOTS; slot = slot + 1) {
        if (!slot_is_active(layout, slot)) {
            continue;
        }
        if (layout.slot_group[slot] >= layout.group_count || layout.slot_max_age_ms[slot] == 0 ||
            layout.slot_max_age_ms[slot] == AGE_UNKNOWN_MS) {
            return false;
        }
    }
    return true;
}

HubTelemetry::HubTelemetry(TelemetryOutlet& outlet) : outlet_(outlet) {}

bool HubTelemetry::attach(const TelemetryLayout& layout,
                          const usb_protocol::Sha256& dictionary_sha256) {
    attached_ = false;
    if (!layout_is_valid(layout) || dictionary_sha256.length() != dictionary_sha256.MAX_BYTES) {
        return false;
    }
    layout_ = layout;
    dictionary_sha256_ = dictionary_sha256;
    for (std::size_t group = 0; group < MAX_GROUPS; group = group + 1) {
        group_acquired_[group] = false;
        group_acquired_us_[group] = 0;
    }
    for (std::size_t slot = 0; slot < MAX_SLOTS; slot = slot + 1) {
        slot_has_value_[slot] = false;
        slot_value_[slot] = 0.0f;
    }
    publishing_ = false;
    attached_ = true;
    return true;
}

void HubTelemetry::apply_group(uint64_t now_us, const wire::RtGroup& group) {
    // D-063: a group is identified by its members, and every present slot must be an active
    // member of that one group.
    uint8_t index = 0;
    bool found = false;
    for (std::size_t slot = 0; slot < MAX_SLOTS; slot = slot + 1) {
        if ((group.present & (1u << slot)) == 0) {
            continue;
        }
        if (!slot_is_active(layout_, slot) || (found && layout_.slot_group[slot] != index)) {
            counters_.groups_refused = counters_.groups_refused + 1;
            return;
        }
        index = layout_.slot_group[slot];
        found = true;
    }
    if (!found) {
        counters_.groups_refused = counters_.groups_refused + 1;
        return;
    }

    // An emitted group is complete (D-063), so a member it leaves out was dropped by the
    // sender: it shows no data until it is sent again, never its previous value.
    for (std::size_t slot = 0; slot < MAX_SLOTS; slot = slot + 1) {
        if (!slot_is_active(layout_, slot) || layout_.slot_group[slot] != index) {
            continue;
        }
        const bool present = (group.present & (1u << slot)) != 0;
        slot_has_value_[slot] = present;
        slot_value_[slot] = present ? group.values[slot] : 0.0f;
    }

    if (group.age_ms == AGE_UNKNOWN_MS) {
        // The source said it does not know how old this is. Stale, not fresh at age zero.
        group_acquired_[index] = false;
    } else {
        const uint64_t age_us = static_cast<uint64_t>(group.age_ms) * MICROSECONDS_PER_MILLISECOND;
        group_acquired_[index] = true;
        group_acquired_us_[index] = now_us > age_us ? now_us - age_us : 0;
    }
    counters_.groups_applied = counters_.groups_applied + 1;
}

void HubTelemetry::on_tick(uint64_t now_us, const wire::RtGroup* acquired, std::size_t count) {
    if (!attached_) {
        return;
    }
    for (std::size_t index = 0; index < count && acquired != nullptr; index = index + 1) {
        apply_group(now_us, acquired[index]);
    }

    const uint32_t hz = outlet_.granted_hz();
    if (hz == 0) {
        // Nobody is subscribed. The next subscription gets its first event at once.
        publishing_ = false;
        return;
    }
    const uint64_t period_us = MICROSECONDS_PER_SECOND / hz;
    if (publishing_ && now_us - last_event_us_ < period_us) {
        return;
    }
    publishing_ = true;
    last_event_us_ = now_us;
    build_event(now_us, event_);
    outlet_.publish(event_);
    counters_.events_published = counters_.events_published + 1;
}

uint16_t HubTelemetry::group_max_age_ms(uint8_t group) const {
    // A group declares no age of its own; it is stale as soon as its strictest member is.
    uint16_t strictest = 0;
    bool found = false;
    for (std::size_t slot = 0; slot < MAX_SLOTS; slot = slot + 1) {
        if (!slot_is_active(layout_, slot) || layout_.slot_group[slot] != group) {
            continue;
        }
        if (!found || layout_.slot_max_age_ms[slot] < strictest) {
            strictest = layout_.slot_max_age_ms[slot];
            found = true;
        }
    }
    return strictest;
}

uint16_t HubTelemetry::group_age_ms(uint8_t group, uint64_t now_us) const {
    if (!group_acquired_[group]) {
        return AGE_UNKNOWN_MS;
    }
    const uint64_t acquired_us = group_acquired_us_[group];
    const uint64_t age_ms =
        now_us > acquired_us ? (now_us - acquired_us) / MICROSECONDS_PER_MILLISECOND : 0;
    return static_cast<uint16_t>(age_ms > AGE_SATURATED_MS ? AGE_SATURATED_MS : age_ms);
}

void HubTelemetry::build_event(uint64_t now_us, usb_protocol::TelemetryEvent& out) const {
    out = usb_protocol::TelemetryEvent();
    if (!attached_) {
        return;
    }
    out.dictionary_sha256 = dictionary_sha256_;
    out.monotonic_us = now_us;

    bool group_stale[MAX_GROUPS] = {};
    for (std::size_t group = 0; group < layout_.group_count; group = group + 1) {
        const uint8_t index = static_cast<uint8_t>(group);
        const uint16_t age = group_age_ms(index, now_us);
        usb_protocol::AcquisitionAge& entry = out.ages[out.age_count];
        entry.acquisition_group = index;
        entry.age_ms = age;
        entry.stale = age == AGE_UNKNOWN_MS || age > group_max_age_ms(index);
        group_stale[group] = entry.stale;
        out.age_count = out.age_count + 1;
    }

    for (std::size_t slot = 0; slot < MAX_SLOTS; slot = slot + 1) {
        if (!slot_is_active(layout_, slot)) {
            continue;
        }
        const uint8_t group = layout_.slot_group[slot];
        const float value = slot_value_[slot];
        usb_protocol::TelemetrySignal& signal = out.signals[out.signal_count];
        signal.slot = static_cast<uint32_t>(slot);
        signal.acquisition_group = group;
        // Invariant 2 and D-084: a value only while its group is not stale, and every member of
        // a stale group invalid together, whatever age the member itself declares. An invalid
        // signal carries zero, never its last value. layout_is_valid() held the group in range.
        signal.valid = slot_has_value_[slot] && !std::isnan(value) && !group_stale[group];
        signal.value = signal.valid ? value : 0.0f;
        out.signal_count = out.signal_count + 1;
    }
}

}  // namespace hub_runtime
}  // namespace obduck
