#include "obduck/gauge_ui/sim_source.hpp"

#include <cmath>

namespace obduck {
namespace gauge_ui {
namespace {

constexpr float TWO_PI = 6.28318530717958647692f;

// Default waveform for a slot nobody configured. Deliberately anonymous: a 0..100 sweep
// whose period is a function of the slot index, so eight signals move at eight visibly
// different rates and none of them claims to be an engine.
SimSlotConfig default_config_for_slot(std::size_t slot) {
    SimSlotConfig config;
    config.min = 0.0f;
    config.max = 100.0f;
    config.period_ms = 3000u + (static_cast<uint32_t>(slot) * 700u);
    config.phase_ms = static_cast<uint32_t>(slot) * 250u;
    config.waveform = Waveform::SINE;
    return config;
}

// Normalized 0..1 position within the waveform.
float normalized_at(const SimSlotConfig& config, uint32_t now_ms) {
    const uint32_t period = config.period_ms == 0 ? 1u : config.period_ms;
    const uint32_t position = (now_ms + config.phase_ms) % period;
    const float phase = static_cast<float>(position) / static_cast<float>(period);

    switch (config.waveform) {
        case Waveform::SINE:
            return 0.5f + (0.5f * std::sin(TWO_PI * phase));
        case Waveform::TRIANGLE:
            return phase < 0.5f ? (2.0f * phase) : (2.0f * (1.0f - phase));
        case Waveform::RAMP:
            return phase;
        case Waveform::SQUARE:
            return phase < 0.5f ? 0.0f : 1.0f;
        case Waveform::CONSTANT:
            return 0.0f;
    }
    return 0.0f;
}

}  // namespace

void SimulatedSource::detach() {
    dictionary_ = nullptr;
    for (std::size_t index = 0; index < MAX_ACQUISITION_GROUPS; index++) {
        group_enabled_[index] = false;
        group_age_offset_ms_[index] = 0;
        group_interval_ms_[index] = 0;
        group_next_due_ms_[index] = 0;
        group_started_[index] = false;
    }
    for (std::size_t index = 0; index < MAX_SLOTS_PER_TOPIC; index++) {
        slots_[index] = SimSlotConfig();
    }
}

void SimulatedSource::attach(const SignalDictionary& dictionary) {
    detach();
    dictionary_ = &dictionary;

    for (std::size_t index = 0; index < MAX_SLOTS_PER_TOPIC; index++) {
        slots_[index] = default_config_for_slot(index);
    }

    for (std::size_t index = 0; index < dictionary.group_count(); index++) {
        const AcquisitionGroup* group = dictionary.group_at(index);
        if (group == nullptr) {
            continue;
        }
        group_enabled_[index] = true;
        // The dictionary's declared rate is the cadence. A group whose rate cannot produce
        // a whole millisecond interval is clamped to 1 ms rather than to zero, which would
        // emit on every call forever.
        const float interval = group->rate_hz > 0.0f ? (1000.0f / group->rate_hz) : 1000.0f;
        uint32_t interval_ms = static_cast<uint32_t>(interval);
        if (interval_ms == 0) {
            interval_ms = 1;
        }
        group_interval_ms_[index] = interval_ms;
    }
}

bool SimulatedSource::configure_signal(const char* signal_name, const SimSlotConfig& config) {
    if (dictionary_ == nullptr) {
        return false;
    }
    const uint8_t slot = dictionary_->slot_for_name(signal_name);
    if (slot == SLOT_INVALID || slot >= MAX_SLOTS_PER_TOPIC) {
        return false;
    }
    slots_[slot] = config;
    return true;
}

void SimulatedSource::set_group_enabled(uint8_t group_index, bool enabled) {
    if (group_index >= MAX_ACQUISITION_GROUPS) {
        return;
    }
    group_enabled_[group_index] = enabled;
}

bool SimulatedSource::group_enabled(uint8_t group_index) const {
    if (group_index >= MAX_ACQUISITION_GROUPS) {
        return false;
    }
    return group_enabled_[group_index];
}

void SimulatedSource::set_group_age_offset_ms(uint8_t group_index, uint16_t offset_ms) {
    if (group_index >= MAX_ACQUISITION_GROUPS) {
        return;
    }
    group_age_offset_ms_[group_index] = offset_ms;
}

float SimulatedSource::value_for_slot(uint8_t slot, uint32_t now_ms) const {
    if (dictionary_ == nullptr || slot >= MAX_SLOTS_PER_TOPIC) {
        return 0.0f;
    }
    const SignalDescriptor* descriptor = dictionary_->descriptor_for_slot(slot);
    if (descriptor == nullptr || descriptor->status != SignalStatus::ACTIVE) {
        return 0.0f;
    }

    const SimSlotConfig& config = slots_[slot];
    const float normalized = normalized_at(config, now_ms);

    // The dictionary says what kind of thing this is, so the simulator does not have to be
    // told twice. A bool signal is 0.0 or 1.0 on the wire (schema/signals.yaml).
    if (descriptor->type == SignalType::BOOL) {
        return normalized >= 0.5f ? 1.0f : 0.0f;
    }
    return config.min + (normalized * (config.max - config.min));
}

std::size_t SimulatedSource::sample(uint32_t now_ms, SampleGroup* out, std::size_t capacity) {
    if (dictionary_ == nullptr || out == nullptr || capacity == 0) {
        return 0;
    }

    std::size_t written = 0;

    for (std::size_t group_index = 0; group_index < dictionary_->group_count(); group_index++) {
        if (written >= capacity) {
            break;
        }
        if (!group_enabled_[group_index]) {
            continue;
        }

        if (!group_started_[group_index]) {
            group_started_[group_index] = true;
            group_next_due_ms_[group_index] = now_ms;
        } else if (static_cast<int32_t>(now_ms - group_next_due_ms_[group_index]) < 0) {
            continue;  // not due yet
        }

        // Re-arm from the deadline, not from now, so a late call does not shift the
        // cadence permanently. A caller that vanished for longer than one interval is
        // resynchronised to now rather than allowed to burst.
        const uint32_t interval = group_interval_ms_[group_index];
        group_next_due_ms_[group_index] += interval;
        if (static_cast<int32_t>(now_ms - group_next_due_ms_[group_index]) >= 0) {
            group_next_due_ms_[group_index] = now_ms + interval;
        }

        SampleGroup& group = out[written];
        group = SampleGroup();
        group.group_index = static_cast<uint8_t>(group_index);
        group.age_ms = group_age_offset_ms_[group_index];
        group.present = 0;

        for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot++) {
            const SignalDescriptor* descriptor =
                dictionary_->descriptor_for_slot(static_cast<uint8_t>(slot));
            if (descriptor == nullptr || descriptor->status != SignalStatus::ACTIVE) {
                continue;
            }
            if (descriptor->group_index != group_index) {
                continue;
            }
            group.present = static_cast<uint16_t>(group.present | (1u << slot));
            group.values[slot] = value_for_slot(static_cast<uint8_t>(slot), now_ms);
        }

        if (group.present == 0) {
            continue;  // a declared group with no active slot publishes nothing
        }
        written++;
    }

    return written;
}

}  // namespace gauge_ui
}  // namespace obduck
