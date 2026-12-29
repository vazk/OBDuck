#pragma once

// The Gauge's settings mode (D-104, docs/10-display-ui.md § Interaction model), decided here and
// drawn by gauge_render.
//
// A long press opens settings mode. It shows one option a page, full screen, with one large round
// button. A vertical swipe moves to the next page (up) or the previous one (down), and the pages
// wrap around. A tap on the button acts. The pages are Reset peaks, Device info and Exit. Settings
// mode closes on a long press, on Exit, or after SETTINGS_TIMEOUT_MS without a touch, because it
// covers the gauges and their warnings. Reset peaks acts on one tap, confirmed by "Peaks reset" for
// PEAKS_RESET_SHOWN_MS, with no second question.
//
// Outside settings mode a horizontal swipe changes views and nothing else acts: a tap is what a
// hand brushing the screen over a bump makes. Inside, a horizontal swipe does nothing.
//
// Nothing here leaves the Gauge. Every effect is local (Reset peaks is LayoutInterpreter's
// reset_peaks(), D-100), and none is a Hub or Console action (PROJECT.md invariant 12). Nothing
// here reads a signal, so no setting can be triggered by `rt`.
//
// The clock is the caller's, a monotonic millisecond count that may wrap. Nothing allocates
// (D-092). One task owns a SettingsMode: the Gauge's main task, which also applies the plans.

#include <cstdint>

namespace obduck {
namespace gauge_ui {

constexpr uint32_t SETTINGS_TIMEOUT_MS = 10000;
constexpr uint32_t PEAKS_RESET_SHOWN_MS = 1000;

// In the order a swipe up visits them, from the page a long press opens on.
enum class SettingsPage : uint8_t {
    RESET_PEAKS = 0,
    DEVICE_INFO = 1,
    EXIT = 2
};
constexpr uint8_t SETTINGS_PAGE_COUNT = 3;

// One recognised touch. A swipe is named by the way the finger moved: SWIPE_UP moves up the screen.
// A tap is on a page's button or elsewhere: the caller knows where the button is drawn
// (gauge_render's settings_button_hit()); outside settings mode it does not matter.
enum class TouchInput : uint8_t {
    SWIPE_LEFT = 0,
    SWIPE_RIGHT = 1,
    SWIPE_UP = 2,
    SWIPE_DOWN = 3,
    LONG_PRESS = 4,
    TAP_ON_BUTTON = 5,
    TAP_ELSEWHERE = 6
};

// What the caller does about an input. OPENED, CLOSED and PAGE_CHANGED change only what the
// renderer is told to draw.
enum class SettingsEffect : uint8_t {
    NONE = 0,
    NEXT_VIEW,
    PREVIOUS_VIEW,
    OPENED,
    CLOSED,
    PAGE_CHANGED,
    RESET_PEAKS
};

class SettingsMode {
public:
    // Applies one input at `now_ms`. Settings mode that has gone SETTINGS_TIMEOUT_MS without a
    // touch is closed first, so the input is judged as outside it. Inside, every input restarts
    // the timeout, the ones that do nothing included.
    SettingsEffect input(TouchInput touch, uint32_t now_ms);

    // Closes settings mode once SETTINGS_TIMEOUT_MS have passed since its last touch. Returns
    // true on the call that closes it. Call it every tick.
    bool advance(uint32_t now_ms);

    bool open() const {
        return open_;
    }
    // The page shown; RESET_PEAKS while closed.
    SettingsPage page() const {
        return page_;
    }
    // Whether "Peaks reset" shows at `now_ms`: for PEAKS_RESET_SHOWN_MS after Reset peaks acted,
    // while settings mode stays open on its page.
    bool peaks_reset_shown(uint32_t now_ms) const;

private:
    void close();

    bool open_ = false;
    SettingsPage page_ = SettingsPage::RESET_PEAKS;
    uint32_t last_touch_ms_ = 0;
    bool acknowledging_ = false;
    uint32_t reset_at_ms_ = 0;
};

// One press, from finger down to finger up, yields at most one input: the first of its swipe, its
// long press or, on its release, its tap. LVGL reports a short click on the release of a press that
// swiped (its root does not scroll), and a swipe after a long press, so without this one press
// could page and tap, or open settings mode and then page it. A tap is a release that came before
// the long press, neither swiped nor moved past LVGL's scroll limit.
enum class PressEvent : uint8_t {
    PRESSED = 0,
    SWIPE_LEFT,
    SWIPE_RIGHT,
    SWIPE_UP,
    SWIPE_DOWN,
    LONG_PRESSED,
    // A release before the long press. `moved` is LVGL's lv_indev_get_press_moved().
    SHORT_RELEASED
};

class PressInputs {
public:
    // Returns true, with the press's input in `out`, when `event` is it. A tap is reported as
    // TAP_ELSEWHERE; the caller knows where the button is.
    bool on(PressEvent event, bool moved, TouchInput& out);

private:
    bool claimed_ = false;
};

}  // namespace gauge_ui
}  // namespace obduck
