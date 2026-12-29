#pragma once

// A layout is DATA. Never code.
//
// docs/10-display-ui.md: a display bundle "contains declarative data only - no scripts or
// executable extensions". So a Widget below is a struct of scalars, and a Channel is scalars
// and one signal NAME. There is no expression field, no bytecode, no callback, no shader, and no
// place to put one. A Gauge renders a signal it was not built for because the DICTIONARY told it
// how, not because it ran something the network sent it. The one arithmetic a channel carries,
// display = gain x value + offset, is two numbers, never a program.
//
// The one field that carries meaning is `signal_name`. Invariant 8: layouts reference signals
// by name, never by slot index. There is deliberately no slot field on Channel - not an ignored
// one, not an optional one. A layout that could carry a slot index is a layout somebody will
// eventually fill in.
//
// `source_unit` is the channel's half of invariant 1 (D-100). The gain and offset were written
// for one dictionary unit, and a dictionary that resolves `map_kpa` to a signal in psi would
// turn them into a confident wrong number, which is worse than a blank gauge. So every channel
// names the unit it converts from, and the interpreter refuses the mismatch: that channel is
// UNAVAILABLE and its gain is never applied.
//
// THE MODEL IS DISPLAY BUNDLE FORMAT 2's (D-100). A view owns its channels and its xy reference
// points, as the wire's ViewV2 does: widget k takes the channel_count channels that follow
// widget k-1's, and the same for reference points, so the counts add up to each list's length.
// A Gauge decodes one format (D-105), so this is the only model.
//
// NOT DEFINED HERE: how a layout is serialized. That is docs/14-wire-format.md § "Display bundle
// format 2 - frozen" and schema/display.proto; the display_bundle component decodes it into
// this model, field by field from a zero start, and validates it before anything here sees it.
// This header is the in-memory shape the interpreter consumes. The bounds below are
// display.options' bounds, and display_bundle static_asserts that they agree.

#include "obduck/gauge_ui/dictionary.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_ui {

constexpr std::size_t MAX_WIDGETS_PER_VIEW = 8;
constexpr std::size_t MAX_VIEWS_PER_LAYOUT = 8;
constexpr std::size_t MAX_STYLES_PER_LAYOUT = 16;
constexpr std::size_t MAX_CHANNELS_PER_VIEW = 16;
constexpr std::size_t MAX_CHANNELS_PER_WIDGET = 8;
constexpr std::size_t MAX_REFERENCE_POINTS_PER_VIEW = 102;
constexpr std::size_t MAX_REFERENCE_POINTS_PER_WIDGET = 51;
constexpr std::size_t MAX_LABEL_BYTES = 16;
constexpr std::size_t MAX_VIEW_NAME_BYTES = 24;
constexpr uint8_t MAX_DECIMALS = 3;
// The widest value a scale may produce, sign included (docs/14: VALUE_TOO_WIDE).
constexpr std::size_t MAX_VALUE_CHARS = 5;
constexpr uint8_t LAYOUT_INDEX_NONE = 0xFFu;
// A layout's brightness, in percent of the panel's maximum (D-101): 0 is unset, when the Gauge
// uses its built-in level, and otherwise 20 to 100 (docs/14: BRIGHTNESS_INVALID).
constexpr uint8_t BRIGHTNESS_PERCENT_UNSET = 0;
constexpr uint8_t MIN_BRIGHTNESS_PERCENT = 20;
constexpr uint8_t MAX_BRIGHTNESS_PERCENT = 100;

enum class WidgetKind : uint8_t {
    // Round sweep with a needle. The dirty region is the needle, not the dial.
    DIAL = 0,
    // Numeric readout.
    NUMBER = 1,
    // Linear bar.
    BAR = 2,
    // On/off indicator for a bool signal.
    LAMP = 3,
    // Two arcs, one channel each.
    DUAL = 4,
    // 2 to 8 bars sharing one scale.
    COLUMNS = 5,
    // A dot on two axes, with a trail and a peak envelope.
    GFORCE = 6,
    // A trace over time.
    STRIP = 7,
    // One channel against another, with an optional reference run.
    XY = 8
};

// The editor keeps hardware revisions distinct even where their panel geometry is the same.
// This is not a wire value: display_bundle maps obduck.display.DisplayProfile into it through
// docs/14's explicit table (wire 1, 2 and 5), so the numbers here differ from the wire's.
enum class DisplayProfileId : uint8_t {
    WAVESHARE_143_SH8601 = 0,
    WAVESHARE_143_CO5300 = 1,
    // Wire value 5, the 1.75 inch round board. It is named for its panel controller once the
    // board is identified (D-100); its geometry matches the 1.43 inch board's.
    ROUND_175 = 2,
    UNKNOWN = 0xFFu
};

struct PanelExtent {
    uint16_t width = 0;
    uint16_t height = 0;
};

bool panel_extent(DisplayProfileId profile, PanelExtent& extent_out);

// The compiled style a style record names (schema/gauge_styles/index.json's order). The values
// are display.proto's GaugeStyle numbers, and display_bundle static_asserts that they agree.
enum class StyleId : uint8_t {
    ROUNDED_RING = 1,
    NEEDLE_DIAL = 2,
    GLOW_ARC = 3,
    FLAT_BLOCK = 4,
    LED_SEGMENTS = 5,
    TICK_SCALE = 6,
    FINE_LINE = 7
};
constexpr uint8_t STYLE_ID_LAST = 7;

// A palette's value typeface, compiled into the firmware. display.proto's ValueFont numbers.
enum class ValueFont : uint8_t {
    NUNITO_800 = 1,
    OUTFIT_500 = 2,
    INTER_600 = 3,
    MANROPE_700 = 4,
    BARLOW_CONDENSED_600 = 5,
    OSWALD_500 = 6,
    JOST_500 = 7,
    RUSSO_ONE_400 = 8,
    ORBITRON_600 = 9,
    AUDIOWIDE_400 = 10,
    BEBAS_NEUE_400 = 11,
    SPACE_GROTESK_600 = 12,
    TEKO_600 = 13,
    SAIRA_CONDENSED_700 = 14,
    SHARE_TECH_MONO_400 = 15,
    SAIRA_CONDENSED_600 = 16,
    CHAKRA_PETCH_600 = 17,
    INTER_300 = 18,
    JETBRAINS_MONO_500 = 19
};
constexpr uint8_t VALUE_FONT_LAST = 19;

// The unit a channel displays in. It selects text from display_unit_text(); it never converts
// anything. display.proto's DisplayUnit numbers. UNSPECIFIED is a lamp channel's.
enum class DisplayUnit : uint8_t {
    UNSPECIFIED = 0,
    BAR = 1,
    PSI = 2,
    KPA = 3,
    DEGC = 4,
    DEGF = 5,
    KPH = 6,
    MPH = 7,
    RPM = 8,
    PCT = 9,
    V = 10,
    AFR = 11,
    LAMBDA = 12,
    G = 13,
    COUNT = 14
};
constexpr uint8_t DISPLAY_UNIT_LAST = 14;

// The compiled unit text, UTF-8, from schema/gauge_catalogue/types.json. "" for COUNT and
// UNSPECIFIED, and for a value this table does not have.
const char* display_unit_text(DisplayUnit unit);

// Bits of Widget::flags, display.proto's WidgetFlag.
constexpr uint8_t WIDGET_FLAG_SHOW_VALUE = 1u;
constexpr uint8_t WIDGET_FLAG_SHOW_LABEL = 2u;
constexpr uint8_t WIDGET_FLAG_SHOW_PEAK = 4u;
constexpr uint8_t WIDGET_FLAG_SHOW_LEVEL_BAR = 8u;
constexpr uint8_t WIDGET_FLAGS_ALL = 0x0Fu;

// Seven colour roles, each 24-bit RGB. The defaults are a readable dark palette for a layout
// built in code; a decoded bundle assigns every role from the wire.
struct GaugeColors {
    uint32_t background_rgb = 0x000000u;
    uint32_t foreground_rgb = 0xFFFFFFu;
    uint32_t accent_rgb = 0x5EE0B7u;
    uint32_t muted_rgb = 0x6F746Fu;
    uint32_t warning_rgb = 0xE29A4Au;
    uint32_t track_rgb = 0x282828u;
    uint32_t accent2_rgb = 0x48BAF8u;
};

// A style record: one compiled style with one palette. Any widget kind may reference any style.
struct GaugeStyle {
    StyleId style = StyleId::ROUNDED_RING;
    ValueFont value_font = ValueFont::NUNITO_800;
    GaugeColors colors;
    // The firmware caps brightness for a light face.
    bool light_face = false;
};

// One signal on a widget. display = gain x value + offset; the scale, thresholds, target,
// origin and dirty_epsilon are in the display unit. A lamp channel has source_unit "bool", no
// unit, and every numeric field zero and absent.
struct Channel {
    char label[MAX_LABEL_BYTES] = {};

    // Invariant 8. The only reference to a signal a layout may carry.
    char signal_name[MAX_SIGNAL_NAME_BYTES] = {};

    // The dictionary unit the conversion was written for. Required: a dictionary that carries
    // the signal in another unit makes the channel UNAVAILABLE.
    char source_unit[MAX_UNIT_BYTES] = {};

    DisplayUnit unit = DisplayUnit::UNSPECIFIED;
    float gain = 1.0f;
    float offset = 0.0f;
    float minimum = 0.0f;
    float maximum = 100.0f;
    uint8_t decimals = 0;

    // The smallest change worth repainting for, in the display unit: 25 rpm on a tachometer,
    // 0.1 on a voltage readout. 0 repaints on any change.
    //
    // This is the field that makes docs/03-hardware.md's "design gauges as small dirty
    // regions from the start" a property of the layout rather than a habit somebody has to
    // remember, and it is why the interpreter reports dirtiness at all.
    float dirty_epsilon = 0.0f;

    bool has_warn_lo = false;
    float warn_lo = 0.0f;
    bool has_warn_hi = false;
    float warn_hi = 0.0f;
    bool has_target = false;
    float target = 0.0f;
    bool has_origin = false;
    float origin = 0.0f;
};

// A point of an xy reference run, in the display units of its widget's two channels.
struct ReferencePoint {
    float x = 0.0f;
    float y = 0.0f;
};

struct Widget {
    WidgetKind kind = WidgetKind::NUMBER;

    // Index into DisplayLayout::styles. Kept as a bounded reference instead of copying a
    // palette into every widget.
    uint8_t style_index = 0;

    // Placement, so the device layer repaints a rectangle rather than the screen. In panel
    // pixels before any burn-in shift is applied.
    int16_t x = 0;
    int16_t y = 0;
    uint16_t width = 0;
    uint16_t height = 0;

    // This widget's share of its view's channels and reference points.
    uint8_t channel_count = 0;
    uint8_t reference_point_count = 0;

    // dial: 0 is a 270 degree sweep, 1 is 180. bar: 0 horizontal, 1 vertical. Otherwise 0.
    uint8_t variant = 0;
    // WIDGET_FLAG_* bits. 0 shows neither value nor label.
    uint8_t flags = 0;
    // strip: the window in seconds; gforce: the trail in samples; 0 is the default.
    uint16_t param = 0;
};

struct View {
    char name[MAX_VIEW_NAME_BYTES] = {};

    uint8_t widget_count = 0;
    Widget widgets[MAX_WIDGETS_PER_VIEW];

    // In widget order.
    uint8_t channel_count = 0;
    Channel channels[MAX_CHANNELS_PER_VIEW];

    // In widget order: only an xy widget takes any.
    uint8_t reference_point_count = 0;
    ReferencePoint reference_points[MAX_REFERENCE_POINTS_PER_VIEW];

    // Appends a widget with its channels and reference points, setting its two counts. Returns
    // false, changing nothing, when the view has no room, so a layout carrying more than this
    // build can hold is refused rather than silently clipped.
    bool add(const Widget& widget, const Channel* widget_channels, uint8_t count,
             const ReferencePoint* points = nullptr, uint8_t point_count = 0);

    // The index in `channels` of widget `widget_index`'s first channel: the running sum of
    // the earlier widgets' channel_count. Meaningful once validate_layout() has accepted the
    // view, so the counts add up.
    uint8_t first_channel(uint8_t widget_index) const;
    uint8_t first_reference_point(uint8_t widget_index) const;

    // Widget `widget_index`'s channel `channel_index`, or nullptr outside the widget or the
    // view's list.
    const Channel* channel(uint8_t widget_index, uint8_t channel_index) const;
};

struct DisplayLayout {
    DisplayProfileId display_profile = DisplayProfileId::UNKNOWN;
    bool follow_group = false;
    uint8_t default_view_index = 0;
    // One level for the whole Gauge, the project's (D-101). brightness_level() turns it into
    // the level the panel is sent.
    uint8_t brightness_percent = BRIGHTNESS_PERCENT_UNSET;

    uint8_t style_count = 0;
    GaugeStyle styles[MAX_STYLES_PER_LAYOUT];

    uint8_t view_count = 0;
    View views[MAX_VIEWS_PER_LAYOUT];

    bool add_style(const GaugeStyle& style);
    bool add_view(const View& view);
};

// What validate_layout() refuses: the model's own structure, each the docs/14 rule of the same
// name where one exists. The text grammars, the thresholds, the value width and the reference
// run are rules of the wire, which display_bundle checks; this check is what the interpreter
// relies on to index arrays and draw a scale.
enum class LayoutValidationError : uint8_t {
    OK = 0,
    PROFILE_UNKNOWN,
    STYLE_LIMIT_EXCEEDED,
    STYLE_UNSUPPORTED,
    VALUE_FONT_UNSUPPORTED,
    STYLE_COLOR_INVALID,
    BRIGHTNESS_INVALID,
    VIEW_REQUIRED,
    VIEW_LIMIT_EXCEEDED,
    DEFAULT_VIEW_OUT_OF_RANGE,
    VIEW_NAME_NOT_TERMINATED,
    VIEW_NAME_REQUIRED,
    WIDGET_LIMIT_EXCEEDED,
    WIDGET_KIND_INVALID,
    FLAGS_INVALID,
    STYLE_REFERENCE_OUT_OF_RANGE,
    CHANNEL_COUNT_INVALID,
    REFERENCE_COUNT_INVALID,
    BOUNDS_INVALID,
    BOUNDS_OUTSIDE_PANEL,
    CHANNELS_MISMATCH,
    REFERENCE_POINTS_MISMATCH,
    LABEL_NOT_TERMINATED,
    SIGNAL_NAME_NOT_TERMINATED,
    SOURCE_UNIT_NOT_TERMINATED,
    SIGNAL_NAME_REQUIRED,
    SOURCE_UNIT_REQUIRED,
    LAMP_CHANNEL_INVALID,
    DISPLAY_UNIT_INVALID,
    DISPLAY_UNIT_REQUIRED,
    CONVERSION_INVALID,
    SCALE_INVALID,
    DECIMALS_INVALID,
    DIRTY_EPSILON_INVALID
};

const char* layout_validation_error_name(LayoutValidationError error);

struct LayoutValidationResult {
    LayoutValidationError error = LayoutValidationError::OK;
    uint8_t view_index = LAYOUT_INDEX_NONE;
    uint8_t widget_index = LAYOUT_INDEX_NONE;
    // Within the widget, as docs/14 counts it.
    uint8_t channel_index = LAYOUT_INDEX_NONE;
    uint8_t style_index = LAYOUT_INDEX_NONE;

    bool ok() const {
        return error == LayoutValidationError::OK;
    }
};

// Structural validation, safe to run before a dictionary is available. It checks nothing about
// signals: an unknown, retired or differently-typed signal degrades one channel at runtime,
// and the install-time refusal of a known one is display_bundle's (docs/14 step 11).
LayoutValidationResult validate_layout(const DisplayLayout& layout);

// Whether `percent` is a layout's brightness: unset, or 20 to 100.
constexpr bool brightness_percent_valid(uint8_t percent) {
    return percent == BRIGHTNESS_PERCENT_UNSET ||
           (percent >= MIN_BRIGHTNESS_PERCENT && percent <= MAX_BRIGHTNESS_PERCENT);
}

// The Gauge's brightness level (DCS 0x51, 0 to 255) for a layout's `brightness_percent`:
// round(percent x 255 / 100), halves up, or `built_in_level` when it is unset. A percent that
// is not valid, which validate_layout() refuses, also gets the built-in level.
constexpr uint8_t brightness_level(uint8_t brightness_percent, uint8_t built_in_level) {
    return brightness_percent == BRIGHTNESS_PERCENT_UNSET ||
                   !brightness_percent_valid(brightness_percent)
               ? built_in_level
               : static_cast<uint8_t>((static_cast<uint32_t>(brightness_percent) * 255u + 50u) / 100u);
}

// The channel counts a kind takes (docs/14: WidgetV2.channel_count).
bool channel_count_valid(WidgetKind kind, uint8_t count);

// The signal type a kind's channels take: bool for a lamp, f32 for every other kind.
SignalType channel_signal_type(WidgetKind kind);

// A widget and its one channel, for building a single-channel widget without a
// designated-initializer block at every call site. Still data: it fills two structs.
struct OneChannelWidget {
    Widget widget;
    Channel channel;
};

// A widget of `kind` on `signal_name`, converting from `source_unit` with gain 1 and offset 0,
// scaled from `minimum` to `maximum`, showing value and label. A lamp gets a valid lamp channel:
// source unit "bool" and every numeric field zero, whatever is passed.
OneChannelWidget make_widget(const char* signal_name, const char* source_unit, WidgetKind kind,
                             float minimum, float maximum);

// Appends `entry` to `view`. False when the view is full.
bool add_widget(View& view, const OneChannelWidget& entry);

}  // namespace gauge_ui
}  // namespace obduck
