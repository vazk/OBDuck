#pragma once

// IdentifyGauge's pattern, decided here and drawn by the application (D-094,
// docs/17-mvp-usb-protocol.md § IdentifyGauge).
//
// For a requested time, at most 30 seconds, the Gauge shows a full-screen pattern: a ring, the
// word IDENTIFY and a short code the Console shows beside the device record. No signal value
// shows meanwhile. The pattern ends at its deadline or on a request of 0, and a repeat only
// moves the deadline.
//
// IdentifyWindow holds the deadline. The product task requests and the render task asks
// whether to show, so its one piece of state is a single atomic word, read and written whole:
// a render tick never sees half a request.

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_ui {

constexpr uint32_t MAX_IDENTIFY_MS = 30000;

// The longest code, without its terminator.
constexpr std::size_t IDENTIFY_CODE_CHARS = 8;

class IdentifyWindow {
public:
    // Starts, moves or ends the pattern from `now_ms`. Returns the time it will show: the
    // request clamped to MAX_IDENTIFY_MS, or 0 when it ends it.
    uint32_t request(uint32_t duration_ms, uint32_t now_ms);

    // Whether the pattern shows at `now_ms`. Wraps with the millisecond clock. The first call
    // that finds the deadline passed clears it, so an expired window never reads as open again
    // when the clock has moved 2^31 ms on; the render task asks often enough to see it.
    bool showing(uint32_t now_ms) const;

private:
    // The deadline, or OFF. A deadline that lands on OFF is moved one millisecond later.
    // Mutable: clearing an expired deadline changes no observable answer.
    static constexpr uint32_t OFF = 0;
    mutable std::atomic<uint32_t> deadline_ms_{OFF};
};

// The code the pattern shows: the first 8 hex digits of the stable device ID, or on a Gauge
// with none (unprovisioned) the last 6 of its factory MAC. Lower case, NUL terminated. False,
// with `out` empty, when neither is given or `capacity` is under IDENTIFY_CODE_CHARS + 1.
bool identify_code(const uint8_t* device_id, std::size_t device_id_bytes, const uint8_t* mac,
                   std::size_t mac_bytes, char* out, std::size_t capacity);

}  // namespace gauge_ui
}  // namespace obduck
