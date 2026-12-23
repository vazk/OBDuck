// The receive-only Bridge's view of the Hub's RT broadcast. See bridge_rx.hpp.

#include "obduck/bridge_rx/bridge_rx.hpp"

#include "obduck/gauge_ui/rt_adapter.hpp"

#include <cmath>
#include <cstring>

namespace obduck {
namespace bridge_rx {
namespace {

static_assert(usb_protocol::MAX_ACQUISITION_GROUPS >= gauge_ui::MAX_ACQUISITION_GROUPS,
              "a TelemetryEvent holds an age for every group the dictionary may declare");
static_assert(usb_protocol::MAX_TELEMETRY_SIGNALS >= gauge_ui::MAX_SLOTS_PER_TOPIC,
              "a TelemetryEvent holds every slot of the topic");

// An age the Hub's clock says is at least this old: one below the stale sentinel.
constexpr uint64_t AGE_SATURATED_MS = gauge_ui::AGE_MS_SATURATED;

}  // namespace

const char* binding_name(Binding binding) {
    switch (binding) {
        case Binding::WAITING_FOR_HUB: return "WAITING_FOR_HUB";
        case Binding::BOUND: return "BOUND";
        case Binding::DICTIONARY_MISMATCH: return "DICTIONARY_MISMATCH";
    }
    return "UNKNOWN";
}

BridgeReceiver::BridgeReceiver(gauge_ui::SignalDictionary& dictionary, MillisClock clock)
    : dictionary_(dictionary), clock_(clock) {}

void BridgeReceiver::forget_values() {
    snapshot_.reset();
    have_frame_ = false;
    last_t_us_ = 0;
    for (uint64_t& t_us : group_t_us_) {
        t_us = 0;
    }
}

uint8_t BridgeReceiver::group_of(uint16_t present) const {
    for (uint8_t slot = 0; slot < gauge_ui::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        if ((present & (1u << slot)) == 0) {
            continue;
        }
        const gauge_ui::SignalDescriptor* descriptor = dictionary_.descriptor_for_slot(slot);
        if (descriptor != nullptr && descriptor->status == gauge_ui::SignalStatus::ACTIVE) {
            return descriptor->group_index;
        }
    }
    return gauge_ui::GROUP_INVALID;
}

uint16_t BridgeReceiver::group_max_age_ms(uint8_t group) const {
    // A group declares no age of its own; it is stale as soon as its strictest member is.
    uint16_t strictest = 0;
    bool found = false;
    for (uint8_t slot = 0; slot < gauge_ui::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        const gauge_ui::SignalDescriptor* descriptor = dictionary_.descriptor_for_slot(slot);
        if (descriptor == nullptr || descriptor->status != gauge_ui::SignalStatus::ACTIVE ||
            descriptor->group_index != group) {
            continue;
        }
        if (!found || descriptor->max_age_ms < strictest) {
            strictest = descriptor->max_age_ms;
            found = true;
        }
    }
    return strictest;
}

void BridgeReceiver::on_project_beacon(const radio_session::RxMeta& meta,
                                       const beacon::ProjectBeacon& body) {
    if (meta.header.src != HUB_ADDRESS) {
        counters_.dropped_not_hub = counters_.dropped_not_hub + 1;
        return;
    }
    counters_.project_beacons = counters_.project_beacons + 1;
    hub_revision_ = body.project_revision;
    hub_mac_ = meta.source_mac;

    // radio_session has refused another project's beacon already. What is left to decide is
    // whether the Hub is using this Bridge's dictionary. The revision is not compared: whether
    // devices' revisions must match is an open question, and nothing here depends on it.
    const bool same = dictionary_.is_parsed() &&
                      std::memcmp(body.signal_dictionary_sha256.data(), dictionary_.identity().data(),
                                  beacon::DICTIONARY_HASH_BYTES) == 0;
    if (same) {
        if (binding_ != Binding::BOUND) {
            crypto::Sha256Digest announced = {};
            std::memcpy(announced.data(), body.signal_dictionary_sha256.data(), announced.size());
            if (!dictionary_.is_renderable() && !dictionary_.bind_to(announced, MVP_DICT_ID)) {
                return;
            }
            forget_values();
            binding_ = Binding::BOUND;
        }
        return;
    }
    if (binding_ != Binding::DICTIONARY_MISMATCH) {
        counters_.dictionary_mismatches = counters_.dictionary_mismatches + 1;
        forget_values();
        binding_ = Binding::DICTIONARY_MISMATCH;
    }
}

void BridgeReceiver::on_status_beacon(const radio_session::RxMeta& meta,
                                      const beacon::StatusBeacon& body) {
    if (meta.header.src != HUB_ADDRESS) {
        counters_.dropped_not_hub = counters_.dropped_not_hub + 1;
        return;
    }
    counters_.status_beacons = counters_.status_beacons + 1;
    hub_streaming_ = (body.status_flags & beacon::STATUS_FLAG_STREAMING) != 0;
}

void BridgeReceiver::on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) {
    if (meta.header.src != HUB_ADDRESS) {
        counters_.dropped_not_hub = counters_.dropped_not_hub + 1;
        return;
    }
    counters_.rt_frames = counters_.rt_frames + 1;
    if (binding_ != Binding::BOUND) {
        counters_.dropped_unbound = counters_.dropped_unbound + 1;
        return;
    }

    const uint32_t now_ms = clock_ == nullptr ? 0 : clock_();
    const uint64_t t_us = body.header().t_us;
    if (have_frame_) {
        if (meta.header.epoch != last_epoch_) {
            // radio_session refuses an older epoch, so a different one is newer: the Hub
            // restarted, its clock began again, and what it said before is no longer current.
            counters_.hub_restarts = counters_.hub_restarts + 1;
            forget_values();
        } else if (t_us <= last_t_us_) {
            // Latest value wins. An older frame applied now would refresh its groups with
            // data the newest frame already superseded.
            counters_.dropped_out_of_order = counters_.dropped_out_of_order + 1;
            return;
        }
    }
    have_frame_ = true;
    last_epoch_ = meta.header.epoch;
    last_t_us_ = t_us;
    last_frame_ms_ = now_ms;
    snapshot_.note_frame(now_ms);

    wire::RtGroup group;
    for (std::size_t index = 0; index < body.group_count(); index = index + 1) {
        if (!body.group_at(index, group)) {
            continue;
        }
        const gauge_ui::IngestStatus status =
            gauge_ui::apply_rt_group(snapshot_, dictionary_, body.header(), group, now_ms);
        if (status != gauge_ui::IngestStatus::OK) {
            counters_.groups_refused = counters_.groups_refused + 1;
            continue;
        }
        const uint8_t group_index = group_of(group.present);
        if (group_index < gauge_ui::MAX_ACQUISITION_GROUPS) {
            group_t_us_[group_index] = t_us;
        }
        counters_.groups_applied = counters_.groups_applied + 1;
    }
}

bool BridgeReceiver::receiving(uint32_t now_ms) const {
    return binding_ == Binding::BOUND && have_frame_ && (now_ms - last_frame_ms_) <= HUB_SILENCE_MS;
}

void BridgeReceiver::build_event(uint32_t now_ms, usb_protocol::TelemetryEvent& out) const {
    out = usb_protocol::TelemetryEvent();
    if (!dictionary_.is_parsed()) {
        return;
    }
    out.dictionary_sha256.assign(dictionary_.identity().data(), dictionary_.identity().size());
    out.monotonic_us = have_frame_ ? last_t_us_ : 0;
    const bool usable = receiving(now_ms);

    for (std::size_t group = 0; group < dictionary_.group_count(); group = group + 1) {
        const uint8_t index = static_cast<uint8_t>(group);
        const gauge_ui::GroupState& state = snapshot_.group_state(index);
        usb_protocol::AcquisitionAge& age = out.ages[out.age_count];
        age.acquisition_group = index;
        if (!state.ever_updated || state.reported_age_ms == gauge_ui::AGE_MS_STALE_UNKNOWN) {
            // Never heard since binding, or the Hub itself said stale or unknown.
            age.age_ms = gauge_ui::AGE_MS_STALE_UNKNOWN;
            age.stale = true;
        } else {
            // The Hub's age for this group as of the newest frame, entirely on the Hub's clock.
            // A silent Hub's clock stops with its last frame, so the age stops too; the Bridge's
            // own clock is what marks the group stale.
            const uint64_t since_ms = (last_t_us_ - group_t_us_[index]) / 1000u;
            const uint64_t hub_age = state.reported_age_ms + since_ms;
            age.age_ms = static_cast<uint32_t>(hub_age > AGE_SATURATED_MS ? AGE_SATURATED_MS : hub_age);
            age.stale = !usable || snapshot_.group_is_stale(index, group_max_age_ms(index), now_ms);
        }
        out.age_count = out.age_count + 1;
    }

    for (uint8_t slot = 0; slot < gauge_ui::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        const gauge_ui::SignalDescriptor* descriptor = dictionary_.descriptor_for_slot(slot);
        if (descriptor == nullptr || descriptor->status != gauge_ui::SignalStatus::ACTIVE) {
            continue;
        }
        usb_protocol::TelemetrySignal& signal = out.signals[out.signal_count];
        signal.slot = slot;
        signal.acquisition_group = descriptor->group_index;
        const float value = snapshot_.value_for_slot(slot);
        // Invariant 2: a value is sent only while its own group is fresh for this signal. An
        // invalid signal carries zero, never its last value.
        signal.valid = usable && snapshot_.has_value_for_slot(slot) && !std::isnan(value) &&
                       !snapshot_.group_is_stale(descriptor->group_index, descriptor->max_age_ms, now_ms);
        signal.value = signal.valid ? value : 0.0f;
        out.signal_count = out.signal_count + 1;
    }
}

}  // namespace bridge_rx
}  // namespace obduck
