#include "obduck/usb_protocol/telemetry.hpp"

namespace obduck {
namespace usb_protocol {

void TelemetryPublisher::publish(const TelemetryEvent& event) {
    if (pending_) {
        // The Console has not collected the previous event. Overwrite it and count the
        // drop; acquisition does not wait for a reader.
        ++dropped_total_;
        ++dropped_since_take_;
    }
    slot_ = event;
    pending_ = true;
    ++published_total_;
}

bool TelemetryPublisher::take(TelemetryEvent& event_out) {
    if (!pending_) {
        return false;
    }
    event_out = slot_;
    event_out.dropped_since_last = dropped_since_take_;
    pending_ = false;
    dropped_since_take_ = 0;
    ++delivered_total_;
    return true;
}

void TelemetryPublisher::reset() {
    pending_ = false;
    published_total_ = 0;
    delivered_total_ = 0;
    dropped_total_ = 0;
    dropped_since_take_ = 0;
}

}  // namespace usb_protocol
}  // namespace obduck
