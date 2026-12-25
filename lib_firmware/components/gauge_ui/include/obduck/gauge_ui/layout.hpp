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
// NOT DEFINED HERE: how a layout is serialized. That is display bundle format 1, frozen by
// D-094 in docs/14-wire-format.md and schema/display.proto; the display_bundle component
// decodes it into this model, field by field from a zero start, and validates it before
// anything here sees it. This header is the in-memory shape the interpreter consumes. The
// bounds below are display.options' bounds, and display_bundle static_asserts that they agree.

#include "obduck/gauge_ui/dictionary.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_ui {

constexpr std::size_t MAX_WIDGETS_PER_VIEW = 8;
constexpr std::size_t MAX_VIEWS_PER_LAYOUT = 8;
constexpr std::size_t MAX_STYLES_PER_LAYOUT = 16;
constexpr std::size_t MAX_LABEL_BYTES = 16;
constexpr std::size_t MAX_VIEW_NAME_BYTES = 24;
constexpr uint8_t MAX_DECIMALS = 6;
constexpr uint8_t LAYOUT_INDEX_NONE = 0xFFu;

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

// The editor keeps hardware revisions distinct even where their panel geometry is the
// same. This is not a wire value: display_bundle maps obduck.display.DisplayProfile into it
// through docs/14's explicit table (wire 1 to 4 become 0 to 3), so the numbers here may differ
// from the wire's.
enum class DisplayProfileId : uint8_t {
    WAVESHARE_143_SH8601 = 0,
    WAVESHARE_143_CO5300 = 1,
    WAVESHARE_164_CO5300_V1 = 2,
    WAVESHARE_164_CO5300_V2 = 3,
    UNKNOWN = 0xFFu
};

struct PanelExtent {
    uint16_t width = 0;
    uint16_t height = 0;
};

bool panel_extent(DisplayProfileId profile, PanelExtent& extent_out);

struct GaugeColors {
    uint32_t background_rgb = 0x000000u;
    uint32_t foreground_rgb = 0xFFFFFFu;
    uint32_t accent_rgb = 0x5EE0B7u;
    uint32_t muted_rgb = 0x6F746Fu;
    uint32_t warning_rgb = 0xE29A4Au;
};

struct GaugeStyle {
    WidgetKind kind = WidgetKind::NUMBER;
    GaugeColors colors;
};

struct Widget {
    // Invariant 8. The only reference to a signal a layout may carry.
    char signal_name[MAX_SIGNAL_NAME_BYTES] = {};

    // Empty accepts the dictionary's unit. Non-empty must match it exactly or the widget
    // renders unavailable.
    char expect_unit[MAX_UNIT_BYTES] = {};

    char label[MAX_LABEL_BYTES] = {};

    WidgetKind kind = WidgetKind::NUMBER;

    // Index into DisplayLayout::styles. Kept as a bounded reference instead of copying a
    // palette into every widget.
    uint8_t style_index = 0;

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

struct DisplayLayout {
    DisplayProfileId display_profile = DisplayProfileId::UNKNOWN;
    bool follow_group = false;
    uint8_t default_view_index = 0;

    uint8_t style_count = 0;
    GaugeStyle styles[MAX_STYLES_PER_LAYOUT];

    uint8_t view_count = 0;
    View views[MAX_VIEWS_PER_LAYOUT];

    bool add_style(const GaugeStyle& style);
    bool add_view(const View& view);
};

enum class LayoutValidationError : uint8_t {
    OK = 0,
    PROFILE_UNKNOWN,
    STYLE_LIMIT_EXCEEDED,
    VIEW_REQUIRED,
    VIEW_LIMIT_EXCEEDED,
    DEFAULT_VIEW_OUT_OF_RANGE,
    VIEW_NAME_REQUIRED,
    VIEW_NAME_NOT_TERMINATED,
    WIDGET_LIMIT_EXCEEDED,
    WIDGET_KIND_INVALID,
    STYLE_KIND_INVALID,
    STYLE_COLOR_INVALID,
    STYLE_REFERENCE_OUT_OF_RANGE,
    STYLE_KIND_MISMATCH,
    SIGNAL_NAME_REQUIRED,
    SIGNAL_NAME_NOT_TERMINATED,
    EXPECTED_UNIT_NOT_TERMINATED,
    LABEL_NOT_TERMINATED,
    SCALE_INVALID,
    DECIMALS_INVALID,
    DIRTY_EPSILON_INVALID,
    BOUNDS_INVALID,
    BOUNDS_OUTSIDE_PANEL,
    SIGNAL_TYPE_MISMATCH,
    EXPECTED_UNIT_MISMATCH
};

const char* layout_validation_error_name(LayoutValidationError error);

struct LayoutValidationResult {
    LayoutValidationError error = LayoutValidationError::OK;
    uint8_t view_index = LAYOUT_INDEX_NONE;
    uint8_t widget_index = LAYOUT_INDEX_NONE;
    uint8_t style_index = LAYOUT_INDEX_NONE;

    bool ok() const {
        return error == LayoutValidationError::OK;
    }
};

// Structural validation is safe to run before a dictionary is available. Supplying a
// renderable dictionary additionally checks the type and expected unit of signals it knows.
// An unknown/future signal remains valid and degrades only that widget at runtime, matching
// the Console warning policy and docs/09-versioning.md.
LayoutValidationResult validate_layout(const DisplayLayout& layout,
                                       const SignalDictionary* dictionary = nullptr);

// Convenience for building a widget without a designated-initializer block at every call
// site. Still data: it fills a struct and returns it.
Widget make_widget(const char* signal_name, WidgetKind kind, float range_min, float range_max);

}  // namespace gauge_ui
}  // namespace obduck
