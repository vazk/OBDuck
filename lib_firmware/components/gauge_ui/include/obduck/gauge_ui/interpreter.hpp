#pragma once

// The layout interpreter: layout + dictionary + snapshot -> a render plan.
//
// This is the whole of "what to draw", and none of it touches a panel. The device layer
// below it takes a RenderPlan and pushes pixels; it makes no decisions. That split is what
// lets MVP-PLAN.md step 3's three exit criteria be proved by unit tests on a laptop instead
// of by looking at a screen.
//
// Where each invariant is enforced:
//
//   Invariant 1  A dictionary that is absent, unparsed, or never bound to an authenticated
//                identity produces ScreenState::DICTIONARY_UPDATING and WidgetState::BLOCKED
//                for every widget, with value NaN. Not a stale value, not a last value -
//                nothing. A channel whose source_unit disagrees with the dictionary's unit
//                is UNAVAILABLE for the same reason at widget scale, and its gain is never
//                applied (D-100).
//
//   Invariant 2  Freshness is asked of the SNAPSHOT, per acquisition group, against the
//                smallest max_age_ms the group's members declare, so a stale group blanks
//                every member together (D-084). A stale widget is NO_DATA with value
//                NaN. The screen-level frame timeout is a separate, additional badge and
//                is deliberately not what makes a widget stale.
//
//   Invariant 8  resolve() maps a channel's signal_name -> slot through the dictionary, at
//                layout-load and dictionary-change time, exactly as docs/09-versioning.md
//                describes. The resolved slot lives in the interpreter, never in the
//                layout, so there is no way for a slot index to be authored by hand.
//
// Values only ever leave through WidgetRender::value, and every path that is not
// WidgetState::VALUE writes NaN there. A rendering bug downstream therefore draws a blank
// rather than a frozen number - the failure mode is the safe one by construction and not by
// remembering to check state first.

#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck/gauge_ui/snapshot.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_ui {

// docs/09-versioning.md and docs/10-display-ui.md both suggest 500 ms for "no rt frame at
// all". It drives a screen badge only.
constexpr uint32_t DEFAULT_FRAME_TIMEOUT_MS = 500;

enum class WidgetState : uint8_t {
    // A fresh value, converted to the channel's display unit.
    VALUE = 0,
    // The signal resolved but its acquisition group is stale, its value never arrived, or
    // the value carried the NaN "acquisition failed" sentinel.
    NO_DATA = 1,
    // The running dictionary does not carry this name, carries it as a tombstone, or
    // carries it in a unit other than the channel's source_unit. The rest of the view still
    // works (docs/09-versioning.md: degrade per widget, not per screen).
    UNAVAILABLE = 2,
    // No dictionary this Gauge may render from. Nothing is drawn from any signal.
    BLOCKED = 3
};

const char* widget_state_name(WidgetState state);

// The slot `channel` of a widget of `kind` reads, or SLOT_INVALID when the channel is
// UNAVAILABLE: its name is unknown or retired, or the dictionary carries it as another type or
// in a unit other than its source_unit. The dictionary must be renderable; resolve() asks.
uint8_t resolve_channel(const SignalDictionary& dictionary, WidgetKind kind,
                        const Channel& channel);

// A channel's displayed value for a fresh dictionary value: gain x raw + offset, in the
// channel's display unit (D-100). A lamp converts nothing and shows the raw value.
float display_value(WidgetKind kind, const Channel& channel, float raw);

enum class ScreenState : uint8_t {
    // Dictionary bound, every widget resolved, frames arriving.
    OK = 0,
    // Dictionary bound but at least one widget is unavailable. docs/09-versioning.md wants
    // a persistent badge for this.
    DEGRADED = 1,
    // No renderable dictionary yet. Invariant 1; the device may fetch one over ctl.
    DICTIONARY_UPDATING = 2,
    // A protocol/layout compatibility gate failed. Nothing is interpreted or rendered.
    INCOMPATIBLE = 3,
    // A dictionary is ready but this boot has not seen the vehicle/RT plane at all.
    WAITING_FOR_VEHICLE = 4,
    // Frames arrived before, then stopped for longer than the frame timeout.
    NO_SIGNAL = 5
};

const char* screen_state_name(ScreenState state);

struct WidgetRender {
    WidgetState state = WidgetState::BLOCKED;
    WidgetKind kind = WidgetKind::NUMBER;
    // NaN unless state == VALUE.
    float value = 0.0f;
    // The display unit's compiled text (display_unit_text()). It is shown only for a channel
    // whose source_unit the dictionary confirmed, so the conversion that produced `value` was
    // written for the unit the signal is in.
    const char* unit = "";
    const char* label = "";
    uint8_t decimals = 0;
    // A value copy, not a pointer into the active layout. The device renderer can consume a
    // plan without reaching back into interpreter state, and a future atomic layout swap
    // cannot leave the plan holding a dangling palette reference.
    GaugeColors colors;
    // Effective age of this widget's acquisition group when the plan was evaluated.
    uint16_t age_ms = AGE_MS_STALE_UNKNOWN;
    // True when this widget differs from the previous plan by more than the layout's
    // declared dirty_epsilon, or changed state. The device layer repaints exactly these.
    bool dirty = true;
};

struct RenderPlan {
    ScreenState screen = ScreenState::DICTIONARY_UPDATING;
    uint8_t widget_count = 0;
    WidgetRender widgets[MAX_WIDGETS_PER_VIEW];
    // Burn-in pixel shift to apply to the whole view, from PixelShift. A change here makes
    // every widget dirty, because everything moved.
    int8_t shift_x = 0;
    int8_t shift_y = 0;

    std::size_t dirty_count() const;
};

class LayoutInterpreter {
public:
    LayoutInterpreter() = default;

    // Installs a legacy single view and re-resolves it against the current dictionary.
    // Refuses a corrupted public widget_count atomically instead of trusting it as an array
    // bound. New compiled configurations use set_layout(), which performs full validation.
    LayoutValidationResult set_view(const View& view);

    // Installs a complete, structurally valid layout and selects its declared default view.
    // A rejected layout leaves the currently active view/layout untouched.
    LayoutValidationResult set_layout(const DisplayLayout& layout);

    // Local view selection. Navigation wraps and never leaves the device; callers use
    // follows_group() to decide whether an authenticated ctl notification is also needed.
    bool select_view(uint8_t view_index);
    bool next_view();
    bool previous_view();
    uint8_t current_view_index() const {
        return current_view_index_;
    }
    uint8_t view_count() const {
        return has_layout_ ? layout_.view_count : 1;
    }
    bool follows_group() const {
        return has_layout_ && layout_.follow_group;
    }
    const View& current_view() const {
        return view_;
    }
    const GaugeStyle* style_for_widget(uint8_t widget_index) const;

    // Installs the dictionary and re-resolves. Passing nullptr - or a dictionary that is
    // not renderable - is the invariant 1 state, not an error.
    void set_dictionary(const SignalDictionary* dictionary);

    // Protocol/header compatibility is decided above this component. Once marked
    // incompatible the interpreter blanks every value until the caller explicitly clears it.
    void set_incompatible(bool incompatible);

    void set_frame_timeout_ms(uint32_t timeout_ms) {
        frame_timeout_ms_ = timeout_ms;
    }

    // Applies the burn-in offset carried into the next plan.
    void set_pixel_shift(int8_t shift_x, int8_t shift_y);

    // Name -> slot, through the dictionary. Called automatically by set_view and
    // set_dictionary; exposed because a dictionary swap over `ctl` is the interesting case
    // and a test should be able to name it.
    void resolve();

    // How many of the view's widgets resolved to an active slot in a compatible unit.
    std::size_t resolved_widget_count() const;

    void evaluate(const SignalSnapshot& snapshot, uint32_t now_ms, RenderPlan& plan_out);

    // Forgets the previous plan, so the next evaluate() reports everything dirty. The
    // device layer calls this after a full repaint for any other reason.
    void invalidate();

private:
    const SignalDictionary* dictionary_ = nullptr;
    DisplayLayout layout_;
    bool has_layout_ = false;
    uint8_t current_view_index_ = 0;
    View view_;
    uint8_t resolved_slot_[MAX_WIDGETS_PER_VIEW] = {};
    uint32_t frame_timeout_ms_ = DEFAULT_FRAME_TIMEOUT_MS;
    int8_t shift_x_ = 0;
    int8_t shift_y_ = 0;
    bool incompatible_ = false;

    bool have_previous_ = false;
    WidgetState previous_state_[MAX_WIDGETS_PER_VIEW] = {};
    float previous_value_[MAX_WIDGETS_PER_VIEW] = {};
    int8_t previous_shift_x_ = 0;
    int8_t previous_shift_y_ = 0;
};

}  // namespace gauge_ui
}  // namespace obduck
