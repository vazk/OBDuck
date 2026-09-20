#include "obduck/gauge_ui/burn_in.hpp"

namespace obduck {
namespace gauge_ui {
namespace {

// The ring, in units of the configured radius. Position 0 is the origin, so every cycle
// passes back through centre and a panel powered down mid-cycle is not left permanently
// offset.
struct RingOffset {
    int8_t x;
    int8_t y;
};

constexpr RingOffset RING[PIXEL_SHIFT_POSITIONS] = {
    {0, 0},  {1, 0},  {1, 1},  {0, 1},  {-1, 1},
    {-1, 0}, {-1, -1}, {0, -1}, {1, -1},
};

constexpr int8_t MIN_RADIUS_PX = 1;
constexpr int8_t MAX_RADIUS_PX = 4;

// A period short enough to be visible as motion defeats the purpose. One minute is the
// floor; docs/10-display-ui.md asks for "every few minutes".
constexpr uint32_t MIN_PERIOD_MS = 60000;

}  // namespace

void PixelShift::configure(int8_t radius_px, uint32_t period_ms) {
    if (radius_px < MIN_RADIUS_PX) {
        radius_px = MIN_RADIUS_PX;
    }
    if (radius_px > MAX_RADIUS_PX) {
        radius_px = MAX_RADIUS_PX;
    }
    radius_px_ = radius_px;
    period_ms_ = period_ms < MIN_PERIOD_MS ? MIN_PERIOD_MS : period_ms;
    apply_position();
}

void PixelShift::apply_position() {
    shift_x_ = static_cast<int8_t>(RING[position_].x * radius_px_);
    shift_y_ = static_cast<int8_t>(RING[position_].y * radius_px_);
}

bool PixelShift::advance(uint32_t now_ms) {
    if (!started_) {
        started_ = true;
        last_move_ms_ = now_ms;
        position_ = 0;
        apply_position();
        // Position 0 is the origin and the display has not moved, so the first call is not
        // a repaint trigger.
        return false;
    }

    // Unsigned subtraction so the 2^32 ms wrap is a non-event.
    const uint32_t elapsed = now_ms - last_move_ms_;
    if (elapsed < period_ms_) {
        return false;
    }

    // A caller that stopped calling for an hour advances by as many periods as elapsed
    // rather than by one, so the ring keeps its cadence instead of lagging behind wall
    // time forever.
    const uint32_t steps = elapsed / period_ms_;
    last_move_ms_ += steps * period_ms_;

    const int8_t previous_x = shift_x_;
    const int8_t previous_y = shift_y_;
    position_ = (position_ + steps) % PIXEL_SHIFT_POSITIONS;
    apply_position();

    // A whole number of full cycles lands back where it started. Reporting a move that did
    // not happen would cost a full-screen repaint for nothing.
    return shift_x_ != previous_x || shift_y_ != previous_y;
}

}  // namespace gauge_ui
}  // namespace obduck
