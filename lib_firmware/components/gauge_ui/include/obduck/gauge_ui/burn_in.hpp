#pragma once

// Global pixel-shift burn-in mitigation.
//
// docs/03-hardware.md and docs/10-display-ui.md both say to implement this BEFORE the panel
// has 100 hours on it, not after. The reason it is here rather than in fw_gauge is that the
// policy - when to move, how far, in what order, and whether this tick moved - is pure
// arithmetic with a clock argument, and therefore testable on a laptop. Only "add
// (shift_x, shift_y) to every coordinate" is device work.
//
// The shift walks a fixed ring of offsets inside a bounded radius and returns to the origin
// once per cycle. A ring rather than a random walk because a random walk has no bound you
// can state, and a gauge that has wandered eleven pixels off centre is a bug nobody will
// reproduce.
//
// A shift is expensive: everything moved, so the whole view repaints. That is exactly why
// the period is minutes and why changed() exists - the device layer repaints in full only
// on the tick that actually moved.

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_ui {

// Eight offsets around the origin plus the origin itself. Small enough that a 466 px round
// panel loses nothing off the edge, large enough to move a static pixel off its neighbour
// over a cycle.
constexpr std::size_t PIXEL_SHIFT_POSITIONS = 9;

// docs/10-display-ui.md: "a few pixels every few minutes".
constexpr int8_t DEFAULT_PIXEL_SHIFT_RADIUS = 2;
constexpr uint32_t DEFAULT_PIXEL_SHIFT_PERIOD_MS = 180000;  // three minutes

class PixelShift {
public:
    PixelShift() = default;

    // `radius_px` is clamped to 1..4: a shift large enough to be noticed as motion is worse
    // than the burn-in it prevents.
    void configure(int8_t radius_px, uint32_t period_ms);

    // Advances the policy to `now_ms`. Returns true when the offset changed on this call,
    // which is the signal to repaint everything.
    bool advance(uint32_t now_ms);

    int8_t shift_x() const {
        return shift_x_;
    }

    int8_t shift_y() const {
        return shift_y_;
    }

    // Which of the PIXEL_SHIFT_POSITIONS offsets is current. Exposed so a test can assert
    // the ring is walked in order and closes.
    std::size_t position() const {
        return position_;
    }

    uint32_t period_ms() const {
        return period_ms_;
    }

    int8_t radius_px() const {
        return radius_px_;
    }

private:
    void apply_position();

    int8_t radius_px_ = DEFAULT_PIXEL_SHIFT_RADIUS;
    uint32_t period_ms_ = DEFAULT_PIXEL_SHIFT_PERIOD_MS;
    std::size_t position_ = 0;
    int8_t shift_x_ = 0;
    int8_t shift_y_ = 0;
    bool started_ = false;
    uint32_t last_move_ms_ = 0;
};

}  // namespace gauge_ui
}  // namespace obduck
