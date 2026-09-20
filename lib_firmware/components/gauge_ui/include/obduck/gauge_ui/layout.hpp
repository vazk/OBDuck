#pragma once

// A layout is DATA. Never code.
//
// docs/10-display-ui.md: a display bundle "contains declarative data only - no scripts or
// executable extensions". So a Widget below is a struct of scalars and one signal NAME.
// There is no expression field, no bytecode, no callback, no shader, and no place to put
// one. A Gauge renders a signal it was not built for because the DICTIONARY told it how,
// not because it ran something the network sent it.
//
// The one field that carries meaning is `signal_name`. Invariant 8: layouts reference
// signals by name, never by slot index. There is deliberately no slot field on Widget - not
// an ignored one, not an optional one. A layout that could carry a slot index is a layout
// somebody will eventually fill in.
//
// `expect_unit` is the widget's half of invariant 1. A dial drawn for kPa and a dictionary
// that resolved `map_kpa` to a signal in psi are a wrong-units gauge, which is worse than a
// blank one, so the widget declares what it was designed for and the interpreter refuses
// the mismatch. Leaving it empty accepts whatever unit the dictionary carries - correct for
// a bare numeric readout that prints the dictionary's unit string beside the value.
//
// NOT DEFINED HERE: how a Layout is serialized. docs/10-display-ui.md sketches a
// `DisplayConfig` proto for the typed display bundle and that message is not frozen;
// lib_firmware/README.md forbids inventing wire formats in a component. So this header
// defines the in-memory shape the interpreter consumes, and step 5/6 adds the staged,
// hash-checked bundle that produces one (invariant 14).

#include "obduck/gauge_ui/dictionary.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_ui {

constexpr std::size_t MAX_WIDGETS_PER_VIEW = 8;
constexpr std::size_t MAX_LABEL_BYTES = 16;
constexpr std::size_t MAX_VIEW_NAME_BYTES = 24;

enum class WidgetKind : uint8_t {
    // Round sweep with a needle. The dirty region is the needle, not the dial.
    DIAL = 0,
    // Numeric readout.
    NUMBER = 1,
    // Linear bar.
    BAR = 2,
    // On/off indicator for a bool signal.
    LAMP = 3
};

struct Widget {
    // Invariant 8. The only reference to a signal a layout may carry.
    char signal_name[MAX_SIGNAL_NAME_BYTES] = {};

    // Empty accepts the dictionary's unit. Non-empty must match it exactly or the widget
    // renders unavailable.
    char expect_unit[MAX_UNIT_BYTES] = {};

    char label[MAX_LABEL_BYTES] = {};

    WidgetKind kind = WidgetKind::NUMBER;

    float range_min = 0.0f;
    float range_max = 100.0f;

    uint8_t decimals = 0;

    // The smallest change worth repainting for. Declarative, in the signal's own units:
    // 25 rpm on a tachometer, 0.1 on a voltage readout. 0 repaints on any change.
    //
    // This is the field that makes docs/03-hardware.md's "design gauges as small dirty
    // regions from the start" a property of the layout rather than a habit somebody has to
    // remember, and it is why the interpreter reports dirtiness at all.
    float dirty_epsilon = 0.0f;

    // Placement, so the device layer repaints a rectangle rather than the screen. In panel
    // pixels before any burn-in shift is applied.
    int16_t x = 0;
    int16_t y = 0;
    uint16_t width = 0;
    uint16_t height = 0;
};

struct View {
    char name[MAX_VIEW_NAME_BYTES] = {};
    uint8_t widget_count = 0;
    Widget widgets[MAX_WIDGETS_PER_VIEW];

    // Appends a widget. Returns false when the view is full, so a bundle carrying more
    // widgets than this build can hold is refused rather than silently clipped.
    bool add(const Widget& widget);
};

// Convenience for building a widget without a designated-initializer block at every call
// site. Still data: it fills a struct and returns it.
Widget make_widget(const char* signal_name, WidgetKind kind, float range_min, float range_max);

}  // namespace gauge_ui
}  // namespace obduck
