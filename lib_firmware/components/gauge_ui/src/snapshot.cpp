#include "obduck/gauge_ui/snapshot.hpp"

#include <cmath>

namespace obduck {
namespace gauge_ui {

const char* ingest_status_name(IngestStatus status) {
    switch (status) {
        case IngestStatus::OK:
            return "OK";
        case IngestStatus::NO_RENDERABLE_DICTIONARY:
            return "NO_RENDERABLE_DICTIONARY";
        case IngestStatus::UNKNOWN_DICTIONARY:
            return "UNKNOWN_DICTIONARY";
        case IngestStatus::MIXED_ACQUISITION_GROUPS:
            return "MIXED_ACQUISITION_GROUPS";
        case IngestStatus::NO_KNOWN_SLOTS:
            return "NO_KNOWN_SLOTS";
    }
    return "UNKNOWN";
}

void SignalSnapshot::reset() {
    frame_seen_ = false;
    last_frame_ms_ = 0;
    for (std::size_t index = 0; index < MAX_ACQUISITION_GROUPS; index++) {
        groups_[index] = GroupState();
    }
    for (std::size_t index = 0; index < MAX_SLOTS_PER_TOPIC; index++) {
        slot_has_value_[index] = false;
        slot_value_[index] = 0.0f;
    }
}

void SignalSnapshot::note_frame(uint32_t now_ms) {
    frame_seen_ = true;
    last_frame_ms_ = now_ms;
}

uint32_t SignalSnapshot::elapsed_since_frame_ms(uint32_t now_ms) const {
    if (!frame_seen_) {
        return 0;
    }
    // Unsigned subtraction, so a monotonic millisecond counter that wraps at 2^32 (49.7
    // days) still yields the elapsed interval rather than a 49-day jump.
    return now_ms - last_frame_ms_;
}

const GroupState& SignalSnapshot::group_state(uint8_t group_index) const {
    if (group_index >= MAX_ACQUISITION_GROUPS) {
        return invalid_group_;
    }
    return groups_[group_index];
}

uint16_t SignalSnapshot::effective_age_ms(uint8_t group_index, uint32_t now_ms) const {
    if (group_index >= MAX_ACQUISITION_GROUPS) {
        return AGE_MS_STALE_UNKNOWN;
    }
    const GroupState& state = groups_[group_index];
    if (!state.ever_updated || state.reported_age_ms == AGE_MS_STALE_UNKNOWN) {
        return AGE_MS_STALE_UNKNOWN;
    }

    const uint32_t elapsed = now_ms - state.local_update_ms;
    const uint64_t total = static_cast<uint64_t>(state.reported_age_ms) + elapsed;
    if (total >= AGE_MS_SATURATED) {
        return AGE_MS_SATURATED;
    }
    return static_cast<uint16_t>(total);
}

bool SignalSnapshot::group_is_stale(uint8_t group_index, uint16_t max_age_ms,
                                    uint32_t now_ms) const {
    const uint16_t age = effective_age_ms(group_index, now_ms);
    if (age == AGE_MS_STALE_UNKNOWN) {
        return true;
    }
    // A saturated age means "at least this old, and we stopped counting". Comparing it with
    // `>` against a max_age_ms of 65534 - which is a legal, if absurd, declaration - would
    // read as fresh. Treat reaching the ceiling as stale.
    if (age >= AGE_MS_SATURATED) {
        return true;
    }
    return age > max_age_ms;
}

bool SignalSnapshot::sender_silent(uint32_t now_ms) const {
    return silence_limit_ms_ != 0 && frame_seen_ && (now_ms - last_frame_ms_) > silence_limit_ms_;
}

bool SignalSnapshot::group_is_stale(const SignalDictionary& dictionary, uint8_t group_index,
                                    uint32_t now_ms) const {
    if (sender_silent(now_ms)) {
        return true;
    }
    return group_is_stale(group_index, dictionary.group_max_age_ms(group_index), now_ms);
}

bool SignalSnapshot::slot_is_fresh(const SignalDictionary& dictionary, uint8_t slot,
                                   uint32_t now_ms) const {
    const SignalDescriptor* descriptor = dictionary.descriptor_for_slot(slot);
    if (descriptor == nullptr || descriptor->status != SignalStatus::ACTIVE) {
        return false;
    }
    if (!has_value_for_slot(slot) || std::isnan(value_for_slot(slot))) {
        return false;
    }
    return !group_is_stale(dictionary, descriptor->group_index, now_ms);
}

bool SignalSnapshot::has_value_for_slot(uint8_t slot) const {
    if (slot >= MAX_SLOTS_PER_TOPIC) {
        return false;
    }
    return slot_has_value_[slot];
}

float SignalSnapshot::value_for_slot(uint8_t slot) const {
    if (slot >= MAX_SLOTS_PER_TOPIC) {
        return 0.0f;
    }
    return slot_value_[slot];
}

IngestStatus SignalSnapshot::apply_group(const SignalDictionary& dictionary,
                                         uint8_t frame_dict_id, uint8_t frame_topic_id,
                                         uint16_t reported_age_ms, uint16_t present,
                                         const float* values_by_slot, uint32_t now_ms) {
    if (!dictionary.is_renderable()) {
        return IngestStatus::NO_RENDERABLE_DICTIONARY;
    }
    if (frame_dict_id != dictionary.dict_id() || frame_topic_id != dictionary.topic_id()) {
        return IngestStatus::UNKNOWN_DICTIONARY;
    }
    if (values_by_slot == nullptr) {
        return IngestStatus::NO_KNOWN_SLOTS;
    }

    // First pass: which acquisition group does this set of slots belong to? Decided before
    // a single value is written, so a mixed group leaves the snapshot untouched rather
    // than half updated.
    uint8_t group_index = GROUP_INVALID;
    for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot++) {
        if ((present & (1u << slot)) == 0) {
            continue;
        }
        const SignalDescriptor* descriptor =
            dictionary.descriptor_for_slot(static_cast<uint8_t>(slot));
        if (descriptor == nullptr || descriptor->status != SignalStatus::ACTIVE) {
            // A slot this dictionary does not carry, or a tombstone. Never interpreted.
            continue;
        }
        if (group_index == GROUP_INVALID) {
            group_index = descriptor->group_index;
        } else if (group_index != descriptor->group_index) {
            return IngestStatus::MIXED_ACQUISITION_GROUPS;
        }
    }

    if (group_index == GROUP_INVALID || group_index >= MAX_ACQUISITION_GROUPS) {
        return IngestStatus::NO_KNOWN_SLOTS;
    }

    // D-063, in the order the decision states it: clear what the group omits, apply what
    // it carries, then refresh the group's age.
    //
    // An emitted group is complete - the sender includes every active member and sends
    // NaN for one whose acquisition failed - so a member absent from `present` was
    // dropped. Freshness is tracked per group and values per slot; without this clear a
    // dropped member would keep its last value under an age its siblings keep earning,
    // which is invariant 2 failing at the receiver.
    for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot++) {
        const SignalDescriptor* descriptor =
            dictionary.descriptor_for_slot(static_cast<uint8_t>(slot));
        if (descriptor == nullptr || descriptor->status != SignalStatus::ACTIVE ||
            descriptor->group_index != group_index) {
            continue;
        }
        if ((present & (1u << slot)) == 0) {
            slot_has_value_[slot] = false;
            slot_value_[slot] = 0.0f;
        }
    }

    for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot++) {
        if ((present & (1u << slot)) == 0) {
            continue;
        }
        const SignalDescriptor* descriptor =
            dictionary.descriptor_for_slot(static_cast<uint8_t>(slot));
        if (descriptor == nullptr || descriptor->status != SignalStatus::ACTIVE) {
            continue;
        }
        slot_value_[slot] = values_by_slot[slot];
        slot_has_value_[slot] = true;
    }

    groups_[group_index].ever_updated = true;
    groups_[group_index].reported_age_ms = reported_age_ms;
    groups_[group_index].local_update_ms = now_ms;

    return IngestStatus::OK;
}

}  // namespace gauge_ui
}  // namespace obduck
