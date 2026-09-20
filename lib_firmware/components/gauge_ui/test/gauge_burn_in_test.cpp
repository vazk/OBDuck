// Pixel-shift burn-in mitigation.
//
// docs/03-hardware.md and docs/10-display-ui.md both say to implement this before the panel
// has 100 hours on it. "Implemented" has to mean something a test can check, so: the offset
// is bounded, the ring closes, and a tick that did not move does not claim a repaint.

#include "obduck/gauge_ui/burn_in.hpp"
#include "obduck_test.hpp"

#include <cstdlib>

using obduck::gauge_ui::DEFAULT_PIXEL_SHIFT_PERIOD_MS;
using obduck::gauge_ui::DEFAULT_PIXEL_SHIFT_RADIUS;
using obduck::gauge_ui::PIXEL_SHIFT_POSITIONS;
using obduck::gauge_ui::PixelShift;

OBDUCK_TEST(the_first_tick_starts_at_the_origin_and_is_not_a_repaint) {
    PixelShift shift;
    OBDUCK_CHECK(!shift.advance(0));
    OBDUCK_CHECK_EQ(static_cast<int>(shift.shift_x()), 0);
    OBDUCK_CHECK_EQ(static_cast<int>(shift.shift_y()), 0);
    OBDUCK_CHECK_EQ(shift.position(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(nothing_moves_before_the_period_elapses) {
    PixelShift shift;
    shift.configure(2, 120000);
    shift.advance(0);
    for (uint32_t now = 1000; now < 120000; now += 1000) {
        OBDUCK_CHECK(!shift.advance(now));
        OBDUCK_CHECK_EQ(static_cast<int>(shift.shift_x()), 0);
    }
    OBDUCK_CHECK(shift.advance(120000));
    OBDUCK_CHECK(shift.shift_x() != 0 || shift.shift_y() != 0);
}

OBDUCK_TEST(the_offset_never_leaves_the_configured_radius) {
    PixelShift shift;
    shift.configure(3, 60000);
    shift.advance(0);
    for (uint32_t now = 60000; now <= 60000 * 40; now += 60000) {
        shift.advance(now);
        OBDUCK_CHECK(std::abs(static_cast<int>(shift.shift_x())) <= 3);
        OBDUCK_CHECK(std::abs(static_cast<int>(shift.shift_y())) <= 3);
    }
}

OBDUCK_TEST(a_full_cycle_returns_to_the_origin) {
    // A panel powered down halfway through a cycle must not be left permanently offset,
    // and a ring that never revisits centre would do exactly that.
    PixelShift shift;
    shift.configure(2, 60000);
    shift.advance(0);

    bool visited[PIXEL_SHIFT_POSITIONS] = {};
    visited[shift.position()] = true;

    for (std::size_t step = 1; step < PIXEL_SHIFT_POSITIONS; step++) {
        OBDUCK_CHECK(shift.advance(static_cast<uint32_t>(step) * 60000));
        OBDUCK_CHECK_EQ(shift.position(), step);
        OBDUCK_CHECK(!visited[shift.position()]);
        visited[shift.position()] = true;
    }

    for (std::size_t index = 0; index < PIXEL_SHIFT_POSITIONS; index++) {
        OBDUCK_CHECK(visited[index]);
    }

    OBDUCK_CHECK(shift.advance(static_cast<uint32_t>(PIXEL_SHIFT_POSITIONS) * 60000));
    OBDUCK_CHECK_EQ(shift.position(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(static_cast<int>(shift.shift_x()), 0);
    OBDUCK_CHECK_EQ(static_cast<int>(shift.shift_y()), 0);
}

OBDUCK_TEST(every_ring_position_is_distinct) {
    PixelShift shift;
    shift.configure(1, 60000);
    shift.advance(0);

    int seen_x[PIXEL_SHIFT_POSITIONS] = {};
    int seen_y[PIXEL_SHIFT_POSITIONS] = {};
    seen_x[0] = shift.shift_x();
    seen_y[0] = shift.shift_y();

    for (std::size_t step = 1; step < PIXEL_SHIFT_POSITIONS; step++) {
        shift.advance(static_cast<uint32_t>(step) * 60000);
        seen_x[step] = shift.shift_x();
        seen_y[step] = shift.shift_y();
    }

    for (std::size_t a = 0; a < PIXEL_SHIFT_POSITIONS; a++) {
        for (std::size_t b = a + 1; b < PIXEL_SHIFT_POSITIONS; b++) {
            OBDUCK_CHECK(seen_x[a] != seen_x[b] || seen_y[a] != seen_y[b]);
        }
    }
}

OBDUCK_TEST(a_gap_of_exactly_one_whole_cycle_reports_no_move) {
    // A repaint costs the whole screen. Claiming one for a shift that landed back where it
    // started would be paying that cost for nothing.
    PixelShift shift;
    shift.configure(2, 60000);
    shift.advance(0);
    const uint32_t whole_cycle = static_cast<uint32_t>(PIXEL_SHIFT_POSITIONS) * 60000;
    OBDUCK_CHECK(!shift.advance(whole_cycle));
    OBDUCK_CHECK_EQ(shift.position(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_long_gap_catches_up_rather_than_stepping_once) {
    PixelShift shift;
    shift.configure(2, 60000);
    shift.advance(0);
    // Four periods missed in one call - the ring is where wall time says it should be.
    OBDUCK_CHECK(shift.advance(4 * 60000));
    OBDUCK_CHECK_EQ(shift.position(), static_cast<std::size_t>(4));
}

OBDUCK_TEST(an_absurd_radius_or_period_is_clamped_not_honoured) {
    PixelShift shift;
    shift.configure(40, 10);
    OBDUCK_CHECK(shift.radius_px() <= 4);
    OBDUCK_CHECK(shift.period_ms() >= 60000);

    shift.configure(0, 0);
    OBDUCK_CHECK(shift.radius_px() >= 1);
    OBDUCK_CHECK(shift.period_ms() >= 60000);
}

OBDUCK_TEST(the_defaults_are_the_ones_the_hardware_note_asks_for) {
    // "A few pixels every few minutes".
    PixelShift shift;
    OBDUCK_CHECK_EQ(static_cast<int>(shift.radius_px()),
                    static_cast<int>(DEFAULT_PIXEL_SHIFT_RADIUS));
    OBDUCK_CHECK_EQ(shift.period_ms(), DEFAULT_PIXEL_SHIFT_PERIOD_MS);
    OBDUCK_CHECK(DEFAULT_PIXEL_SHIFT_RADIUS >= 1 && DEFAULT_PIXEL_SHIFT_RADIUS <= 4);
    OBDUCK_CHECK(DEFAULT_PIXEL_SHIFT_PERIOD_MS >= 60000);
}
