#pragma once

// Telemetry backpressure.
//
// docs/17-mvp-usb-protocol.md § Live telemetry and commands: "Backpressure drops
// intermediate live events rather than blocking acquisition or radio RT; the next event is
// current state."
//
// That sentence rules out a queue. A queue with a slow reader either grows without bound or
// blocks the writer, and the writer here is the acquisition path on a device attached to a
// moving car. So the publisher holds exactly one slot: publishing overwrites whatever the
// Console has not collected yet and counts the overwrite. The producer's cost is constant
// and independent of the consumer, which is the property usb_telemetry_test measures.

#include "obduck/usb_protocol/messages.hpp"

#include <cstdint>

namespace obduck {
namespace usb_protocol {

class TelemetryPublisher {
public:
    // Called from acquisition. Never blocks, never fails, never allocates. A pending event
    // the consumer has not taken is replaced, because a late telemetry value is worse than
    // none (invariant 3 applied to the Console view).
    void publish(const TelemetryEvent& event);

    // Called from the USB writer. Returns false when nothing is pending. The event returned
    // is current state, and its `dropped_since_last` counts the events overwritten since the
    // previous successful take.
    bool take(TelemetryEvent& event_out);

    bool pending() const {
        return pending_;
    }

    uint32_t published_total() const {
        return published_total_;
    }

    uint32_t delivered_total() const {
        return delivered_total_;
    }

    uint32_t dropped_total() const {
        return dropped_total_;
    }

    void reset();

private:
    TelemetryEvent slot_;
    bool pending_ = false;
    uint32_t published_total_ = 0;
    uint32_t delivered_total_ = 0;
    uint32_t dropped_total_ = 0;
    uint32_t dropped_since_take_ = 0;
};

}  // namespace usb_protocol
}  // namespace obduck
