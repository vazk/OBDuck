#pragma once

// Telemetry backpressure.
//
// docs/17-mvp-usb-protocol.md § Live telemetry and commands: "Backpressure drops
// intermediate live events rather than blocking acquisition or radio RT; the next event is
// current state."
//
// That sentence rules out a queue. A queue with a slow reader either grows without bound or
// blocks the writer, and the writer here is the acquisition path on a device attached to a
// moving car. So the publisher keeps the newest event and nothing else: publishing
// overwrites whatever the Console has not collected yet and counts the overwrite. The
// producer's cost is constant and independent of the consumer, which is the property
// usb_telemetry_test measures.
//
// The two calls run on different tasks: publish() from acquisition, take() from the USB
// writer. The handoff is a lock-free triple buffer so that neither side ever waits for the
// other and neither can read half of one event and half of the next. Three fixed slots:
// one the producer is writing, one the consumer is reading, one in transit between them,
// exchanged with a single atomic. Every slot is touched by exactly one side at a time, so
// there is no torn copy and no critical section on the acquisition path.
//
// Single producer, single consumer. That is the arrangement the design names, and it is
// what makes the lock-free handoff sound; a second producer or consumer would need a
// different structure, not a second instance of this one.

#include "obduck/usb_protocol/messages.hpp"

#include <atomic>
#include <cstdint>

namespace obduck {
namespace usb_protocol {

class TelemetryPublisher {
public:
    TelemetryPublisher() = default;

    // Called from acquisition, and only from there. Never blocks, never fails, never
    // allocates. A pending event the consumer has not taken is replaced and counted as
    // dropped, because a late telemetry value is worse than none (invariant 3 applied to
    // the Console view).
    void publish(const TelemetryEvent& event);

    // Called from the USB writer, and only from there. Returns false when nothing new is
    // pending. The event returned is current state, and its `dropped_since_last` counts
    // the events overwritten since the previous successful take.
    bool take(TelemetryEvent& event_out);

    // True while an event the consumer has not taken is pending. Safe from either side.
    bool pending() const {
        return (middle_.load(std::memory_order_acquire) & FRESH) != 0;
    }

    uint32_t published_total() const {
        return published_.load(std::memory_order_acquire);
    }

    uint32_t delivered_total() const {
        return delivered_.load(std::memory_order_acquire);
    }

    uint32_t dropped_total() const {
        return dropped_.load(std::memory_order_acquire);
    }

    // Only while neither side is running: it rewrites both sides' private state.
    void reset();

private:
    struct Slot {
        TelemetryEvent event;
        // The publish that filled this slot, counted from one. What lets take() report how
        // many events were overwritten between two takes without a shared counter.
        uint32_t generation = 0;
    };

    static constexpr uint8_t INDEX_MASK = 0x03;
    // Set on the middle index by the producer when it hands over a new event; cleared by the
    // consumer when it collects it. Never set by the consumer, never cleared by the producer.
    static constexpr uint8_t FRESH = 0x04;

    Slot slots_[3];
    // Owned by the producer: the slot it fills next.
    uint8_t back_ = 0;
    // Owned by the consumer: the slot it last took and may still be reading.
    uint8_t front_ = 2;
    // In transit. The index the producer last handed over, with FRESH while uncollected.
    std::atomic<uint8_t> middle_{1};

    std::atomic<uint32_t> published_{0};
    std::atomic<uint32_t> delivered_{0};
    std::atomic<uint32_t> dropped_{0};
    // Owned by the consumer.
    uint32_t last_taken_generation_ = 0;
};

}  // namespace usb_protocol
}  // namespace obduck
