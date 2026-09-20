#include "obduck/usb_protocol/telemetry.hpp"

namespace obduck {
namespace usb_protocol {

void TelemetryPublisher::publish(const TelemetryEvent& event) {
    // back_ is the producer's alone: nobody else reads slots_[back_] until the exchange
    // below hands it over.
    Slot& slot = slots_[back_];
    slot.event = event;
    const uint32_t generation = published_.load(std::memory_order_relaxed) + 1;
    slot.generation = generation;

    // Hand it over and take whatever was in transit as the next slot to fill. The release
    // half of the exchange publishes the slot's contents; the acquire half makes the
    // returned slot safe to write, because the consumer released it with its own exchange.
    const uint8_t previous =
        middle_.exchange(static_cast<uint8_t>(back_ | FRESH), std::memory_order_acq_rel);
    if ((previous & FRESH) != 0) {
        // The consumer never collected the previous event. Overwritten, and counted:
        // acquisition does not wait for a reader.
        dropped_.fetch_add(1, std::memory_order_relaxed);
    }
    back_ = static_cast<uint8_t>(previous & INDEX_MASK);
    published_.store(generation, std::memory_order_release);
}

bool TelemetryPublisher::take(TelemetryEvent& event_out) {
    if ((middle_.load(std::memory_order_acquire) & FRESH) == 0) {
        return false;
    }

    // Give the producer the slot this side was holding and take the one in transit. Only
    // the producer sets FRESH and only this side clears it, so after this exchange nothing
    // is pending until the next publish.
    const uint8_t previous = middle_.exchange(front_, std::memory_order_acq_rel);
    front_ = static_cast<uint8_t>(previous & INDEX_MASK);

    // slots_[front_] is now this side's alone.
    const Slot& slot = slots_[front_];
    event_out = slot.event;
    event_out.dropped_since_last = slot.generation - last_taken_generation_ - 1;
    last_taken_generation_ = slot.generation;
    delivered_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void TelemetryPublisher::reset() {
    for (Slot& slot : slots_) {
        slot = Slot();
    }
    back_ = 0;
    front_ = 2;
    middle_.store(1, std::memory_order_release);
    published_.store(0, std::memory_order_release);
    delivered_.store(0, std::memory_order_release);
    dropped_.store(0, std::memory_order_release);
    last_taken_generation_ = 0;
}

}  // namespace usb_protocol
}  // namespace obduck
