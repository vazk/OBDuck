#pragma once

// The receive-only Bridge's view of the Hub's RT broadcast (MVP-PLAN.md step 4b, D-069).
//
// What counts, binding and freshness are rt_receiver's HubReceiver, which the Gauge uses too, so
// the Bridge and a Gauge decide by one rule (invariant 1, invariant 2 and D-084: a stale group
// blanks every member together; a Hub silent for 500 ms blanks everything). This adds the one
// thing only the Bridge does: the Console's TelemetryEvent. It sends nothing: there is no path
// from here to a radio send. The Bridge sets no beacon expectation, because its bundle carries
// no Hub ID; see fw_bridge/README.md for why there is no join.
//
// THE HUB'S CLOCK, UNCHANGED. TelemetryEvent.monotonic_us is the t_us of the newest frame, on
// the Hub's clock, and each group's age_ms is the Hub's own (HubReceiver::group_hub_age_ms()).
//
// Not thread-safe. On a device the radio delivery task calls the upcalls and another task
// builds events; the application serialises them.

#include "obduck/rt_receiver/rt_receiver.hpp"
#include "obduck/usb_protocol/messages.hpp"

#include <cstdint>

namespace obduck {
namespace bridge_rx {

// docs/11-addressing-and-roles.md: the Hub is 0x01, and device B starts at 0x10. The Bridge
// is in no roster, so its address is never assigned; it only fills the session's own-address
// field, which a receive-only device never puts on the air.
constexpr uint8_t HUB_ADDRESS = rt_receiver::HUB_ADDRESS;
constexpr uint8_t BRIDGE_ADDRESS = 0x10;
constexpr uint8_t MVP_DICT_ID = rt_receiver::MVP_DICT_ID;
constexpr uint32_t HUB_SILENCE_MS = rt_receiver::HUB_SILENCE_MS;

using Binding = rt_receiver::Binding;
using ReceiverCounters = rt_receiver::ReceiverCounters;
using MillisClock = rt_receiver::MillisClock;
using rt_receiver::binding_name;

class BridgeReceiver : public rt_receiver::HubReceiver {
public:
    // `dictionary` is parsed and not yet bound, and outlives this object.
    BridgeReceiver(gauge_ui::SignalDictionary& dictionary, MillisClock clock)
        : HubReceiver(dictionary, clock) {
    }

    // The Console's view at `now_ms`: every active signal of the dictionary, each with a value
    // only while it is valid, and every declared group's Hub age and staleness.
    void build_event(uint32_t now_ms, usb_protocol::TelemetryEvent& out) const;
};

}  // namespace bridge_rx
}  // namespace obduck
