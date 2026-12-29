// The Gauge's settings mode (D-104, docs/10-display-ui.md § Interaction model): what opens and
// closes it, the pages and their wrap, what a tap does and where it does nothing, the 10 s
// timeout across the clock's wrap, "Peaks reset" for a second, and one input a press.

#include "obduck/gauge_ui/settings.hpp"
#include "obduck_test.hpp"

using obduck::gauge_ui::PEAKS_RESET_SHOWN_MS;
using obduck::gauge_ui::PressEvent;
using obduck::gauge_ui::PressInputs;
using obduck::gauge_ui::SETTINGS_TIMEOUT_MS;
using obduck::gauge_ui::SettingsEffect;
using obduck::gauge_ui::SettingsMode;
using obduck::gauge_ui::SettingsPage;
using obduck::gauge_ui::TouchInput;

namespace {

int effect(SettingsEffect e) {
    return static_cast<int>(e);
}

int page(SettingsPage p) {
    return static_cast<int>(p);
}

}  // namespace

OBDUCK_TEST(outside_settings_mode_a_horizontal_swipe_changes_views_and_nothing_else_acts) {
    SettingsMode mode;
    OBDUCK_CHECK(!mode.open());
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::SWIPE_LEFT, 100)), effect(SettingsEffect::NEXT_VIEW));
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::SWIPE_RIGHT, 200)), effect(SettingsEffect::PREVIOUS_VIEW));
    // A tap is what a hand brushing the screen over a bump makes: on the gauges it does nothing,
    // wherever it lands.
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::TAP_ON_BUTTON, 300)), effect(SettingsEffect::NONE));
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::TAP_ELSEWHERE, 400)), effect(SettingsEffect::NONE));
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::SWIPE_UP, 500)), effect(SettingsEffect::NONE));
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::SWIPE_DOWN, 600)), effect(SettingsEffect::NONE));
    OBDUCK_CHECK(!mode.open());
    OBDUCK_CHECK(!mode.peaks_reset_shown(600));
}

OBDUCK_TEST(a_long_press_opens_on_reset_peaks_and_a_second_one_closes) {
    SettingsMode mode;
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::LONG_PRESS, 1000)), effect(SettingsEffect::OPENED));
    OBDUCK_CHECK(mode.open());
    OBDUCK_CHECK_EQ(page(mode.page()), page(SettingsPage::RESET_PEAKS));
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::SWIPE_UP, 1500)), effect(SettingsEffect::PAGE_CHANGED));
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::LONG_PRESS, 2000)), effect(SettingsEffect::CLOSED));
    OBDUCK_CHECK(!mode.open());
    // Opened again, it starts on the first page, not where it was left.
    mode.input(TouchInput::LONG_PRESS, 3000);
    OBDUCK_CHECK_EQ(page(mode.page()), page(SettingsPage::RESET_PEAKS));
}

OBDUCK_TEST(a_vertical_swipe_pages_up_to_the_next_and_down_to_the_previous_wrapping_both_ways) {
    SettingsMode mode;
    mode.input(TouchInput::LONG_PRESS, 0);
    const SettingsPage up[] = {SettingsPage::DEVICE_INFO, SettingsPage::EXIT, SettingsPage::RESET_PEAKS,
                               SettingsPage::DEVICE_INFO};
    uint32_t now = 0;
    for (SettingsPage expected : up) {
        now += 100;
        OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::SWIPE_UP, now)), effect(SettingsEffect::PAGE_CHANGED));
        OBDUCK_CHECK_EQ(page(mode.page()), page(expected));
    }
    const SettingsPage down[] = {SettingsPage::RESET_PEAKS, SettingsPage::EXIT, SettingsPage::DEVICE_INFO,
                                 SettingsPage::RESET_PEAKS};
    for (SettingsPage expected : down) {
        now += 100;
        OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::SWIPE_DOWN, now)), effect(SettingsEffect::PAGE_CHANGED));
        OBDUCK_CHECK_EQ(page(mode.page()), page(expected));
    }
}

OBDUCK_TEST(in_settings_mode_a_horizontal_swipe_does_nothing) {
    SettingsMode mode;
    mode.input(TouchInput::LONG_PRESS, 0);
    mode.input(TouchInput::SWIPE_UP, 100);
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::SWIPE_LEFT, 200)), effect(SettingsEffect::NONE));
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::SWIPE_RIGHT, 300)), effect(SettingsEffect::NONE));
    OBDUCK_CHECK(mode.open());
    OBDUCK_CHECK_EQ(page(mode.page()), page(SettingsPage::DEVICE_INFO));
}

OBDUCK_TEST(a_tap_on_the_button_acts_on_its_page_and_a_tap_beside_it_does_nothing) {
    SettingsMode mode;
    mode.input(TouchInput::LONG_PRESS, 0);
    // Reset peaks: one tap, no second question; settings mode stays open on its page.
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::TAP_ELSEWHERE, 100)), effect(SettingsEffect::NONE));
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::TAP_ON_BUTTON, 200)), effect(SettingsEffect::RESET_PEAKS));
    OBDUCK_CHECK(mode.open());
    OBDUCK_CHECK_EQ(page(mode.page()), page(SettingsPage::RESET_PEAKS));
    // Device info changes nothing.
    mode.input(TouchInput::SWIPE_UP, 300);
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::TAP_ON_BUTTON, 400)), effect(SettingsEffect::NONE));
    OBDUCK_CHECK(mode.open());
    // Exit closes; beside its button, it does not.
    mode.input(TouchInput::SWIPE_UP, 500);
    OBDUCK_CHECK_EQ(page(mode.page()), page(SettingsPage::EXIT));
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::TAP_ELSEWHERE, 600)), effect(SettingsEffect::NONE));
    OBDUCK_CHECK(mode.open());
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::TAP_ON_BUTTON, 700)), effect(SettingsEffect::CLOSED));
    OBDUCK_CHECK(!mode.open());
}

OBDUCK_TEST(settings_mode_closes_10_s_after_its_last_touch_and_any_touch_restarts_the_time) {
    SettingsMode mode;
    mode.input(TouchInput::LONG_PRESS, 1000);
    OBDUCK_CHECK(!mode.advance(1000 + SETTINGS_TIMEOUT_MS - 1));
    OBDUCK_CHECK(mode.open());
    // A touch that does nothing (a horizontal swipe) is still a touch.
    mode.input(TouchInput::SWIPE_LEFT, 9000);
    OBDUCK_CHECK(!mode.advance(9000 + SETTINGS_TIMEOUT_MS - 1));
    OBDUCK_CHECK(mode.open());
    OBDUCK_CHECK(mode.advance(9000 + SETTINGS_TIMEOUT_MS));
    OBDUCK_CHECK(!mode.open());
    OBDUCK_CHECK_EQ(page(mode.page()), page(SettingsPage::RESET_PEAKS));
    // It closes once.
    OBDUCK_CHECK(!mode.advance(9000 + SETTINGS_TIMEOUT_MS + 20));
}

OBDUCK_TEST(an_input_after_the_timeout_is_judged_outside_settings_mode) {
    // advance() not called in between: the input itself finds settings mode expired.
    SettingsMode mode;
    mode.input(TouchInput::LONG_PRESS, 0);
    mode.input(TouchInput::SWIPE_UP, 100);
    mode.input(TouchInput::SWIPE_UP, 200);
    OBDUCK_CHECK_EQ(page(mode.page()), page(SettingsPage::EXIT));
    // A tap on where Exit was, late: on the gauges, it does nothing.
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::TAP_ON_BUTTON, 200 + SETTINGS_TIMEOUT_MS)), effect(SettingsEffect::NONE));
    OBDUCK_CHECK(!mode.open());
    // A late horizontal swipe changes the view again; a late long press opens afresh.
    mode.input(TouchInput::LONG_PRESS, 20000);
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::SWIPE_LEFT, 20000 + SETTINGS_TIMEOUT_MS)), effect(SettingsEffect::NEXT_VIEW));
    mode.input(TouchInput::LONG_PRESS, 40000);
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::LONG_PRESS, 40000 + SETTINGS_TIMEOUT_MS)), effect(SettingsEffect::OPENED));
    OBDUCK_CHECK(mode.open());
}

OBDUCK_TEST(the_timeout_is_right_across_the_clock_wrap) {
    SettingsMode mode;
    const uint32_t opened = 0xFFFFF000u;
    mode.input(TouchInput::LONG_PRESS, opened);
    OBDUCK_CHECK(!mode.advance(opened + SETTINGS_TIMEOUT_MS - 1u));  // wrapped past zero
    OBDUCK_CHECK(mode.open());
    OBDUCK_CHECK(mode.advance(opened + SETTINGS_TIMEOUT_MS));
}

OBDUCK_TEST(peaks_reset_shows_for_a_second_after_the_tap_and_goes_with_the_page) {
    SettingsMode mode;
    mode.input(TouchInput::LONG_PRESS, 0);
    OBDUCK_CHECK(!mode.peaks_reset_shown(0));
    mode.input(TouchInput::TAP_ON_BUTTON, 500);
    OBDUCK_CHECK(mode.peaks_reset_shown(500));
    OBDUCK_CHECK(mode.peaks_reset_shown(500 + PEAKS_RESET_SHOWN_MS - 1));
    OBDUCK_CHECK(!mode.peaks_reset_shown(500 + PEAKS_RESET_SHOWN_MS));
    OBDUCK_CHECK(mode.open());
    // A second tap resets again, and shows it again from then.
    OBDUCK_CHECK_EQ(effect(mode.input(TouchInput::TAP_ON_BUTTON, 3000)), effect(SettingsEffect::RESET_PEAKS));
    OBDUCK_CHECK(mode.peaks_reset_shown(3100));
    // Paging away ends it; paging back does not bring it back.
    mode.input(TouchInput::SWIPE_UP, 3200);
    OBDUCK_CHECK(!mode.peaks_reset_shown(3200));
    mode.input(TouchInput::SWIPE_DOWN, 3300);
    OBDUCK_CHECK(!mode.peaks_reset_shown(3300));
    // Nor does it outlive settings mode.
    mode.input(TouchInput::TAP_ON_BUTTON, 4000);
    mode.input(TouchInput::LONG_PRESS, 4100);
    OBDUCK_CHECK(!mode.peaks_reset_shown(4200));
    mode.input(TouchInput::LONG_PRESS, 4300);
    OBDUCK_CHECK(!mode.peaks_reset_shown(4300));
}

OBDUCK_TEST(one_press_yields_one_input_and_a_tap_only_from_a_still_short_press) {
    PressInputs press;
    TouchInput out = TouchInput::TAP_ON_BUTTON;
    // A still, short press is a tap, reported as elsewhere: where the button is, the caller knows.
    OBDUCK_CHECK(!press.on(PressEvent::PRESSED, false, out));
    OBDUCK_CHECK(press.on(PressEvent::SHORT_RELEASED, false, out));
    OBDUCK_CHECK_EQ(static_cast<int>(out), static_cast<int>(TouchInput::TAP_ELSEWHERE));

    // A swipe, and LVGL's short click on its release, is a swipe alone.
    press.on(PressEvent::PRESSED, false, out);
    OBDUCK_CHECK(press.on(PressEvent::SWIPE_UP, false, out));
    OBDUCK_CHECK_EQ(static_cast<int>(out), static_cast<int>(TouchInput::SWIPE_UP));
    OBDUCK_CHECK(!press.on(PressEvent::SHORT_RELEASED, true, out));

    // A long press and a swipe after it in the same press: the long press alone.
    press.on(PressEvent::PRESSED, false, out);
    OBDUCK_CHECK(press.on(PressEvent::LONG_PRESSED, false, out));
    OBDUCK_CHECK_EQ(static_cast<int>(out), static_cast<int>(TouchInput::LONG_PRESS));
    OBDUCK_CHECK(!press.on(PressEvent::SWIPE_LEFT, false, out));

    // A drag too short for a swipe is not a tap.
    press.on(PressEvent::PRESSED, false, out);
    OBDUCK_CHECK(!press.on(PressEvent::SHORT_RELEASED, true, out));

    // Each swipe direction is its own input.
    const PressEvent swipes[] = {PressEvent::SWIPE_LEFT, PressEvent::SWIPE_RIGHT, PressEvent::SWIPE_DOWN};
    const TouchInput inputs[] = {TouchInput::SWIPE_LEFT, TouchInput::SWIPE_RIGHT, TouchInput::SWIPE_DOWN};
    for (int i = 0; i < 3; i++) {
        press.on(PressEvent::PRESSED, false, out);
        OBDUCK_CHECK(press.on(swipes[i], false, out));
        OBDUCK_CHECK_EQ(static_cast<int>(out), static_cast<int>(inputs[i]));
    }
}
