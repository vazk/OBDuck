// The receive-only Bridge's TelemetryEvent. See bridge_rx.hpp.

#include "obduck/bridge_rx/bridge_rx.hpp"

namespace obduck {
namespace bridge_rx {
namespace {

static_assert(usb_protocol::MAX_ACQUISITION_GROUPS >= gauge_ui::MAX_ACQUISITION_GROUPS,
              "a TelemetryEvent holds an age for every group the dictionary may declare");
static_assert(usb_protocol::MAX_TELEMETRY_SIGNALS >= gauge_ui::MAX_SLOTS_PER_TOPIC,
              "a TelemetryEvent holds every slot of the topic");

}  // namespace

void BridgeReceiver::build_event(uint32_t now_ms, usb_protocol::TelemetryEvent& out) const {
    out = usb_protocol::TelemetryEvent();
    const gauge_ui::SignalDictionary& words = dictionary();
    if (!words.is_parsed()) {
        return;
    }
    out.dictionary_sha256.assign(words.identity().data(), words.identity().size());
    out.monotonic_us = newest_t_us();

    for (std::size_t group = 0; group < words.group_count(); group = group + 1) {
        const uint8_t index = static_cast<uint8_t>(group);
        usb_protocol::AcquisitionAge& age = out.ages[out.age_count];
        age.acquisition_group = index;
        if (!group_heard(index)) {
            // Never heard since binding, or the Hub itself said stale or unknown.
            age.age_ms = gauge_ui::AGE_MS_STALE_UNKNOWN;
            age.stale = true;
        } else {
            age.age_ms = group_hub_age_ms(index);
            age.stale = group_stale(index, now_ms);
        }
        out.age_count = out.age_count + 1;
    }

    for (uint8_t slot = 0; slot < gauge_ui::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        const gauge_ui::SignalDescriptor* descriptor = words.descriptor_for_slot(slot);
        if (descriptor == nullptr || descriptor->status != gauge_ui::SignalStatus::ACTIVE) {
            continue;
        }
        usb_protocol::TelemetrySignal& signal = out.signals[out.signal_count];
        signal.slot = slot;
        signal.acquisition_group = descriptor->group_index;
        // Invariant 2 and D-084: a value only while its group is fresh, and every member of a
        // stale group invalid together. An invalid signal carries zero, never its last value.
        signal.valid = slot_valid(slot, now_ms);
        signal.value = signal.valid ? slot_value(slot) : 0.0f;
        out.signal_count = out.signal_count + 1;
    }
}

}  // namespace bridge_rx
}  // namespace obduck
