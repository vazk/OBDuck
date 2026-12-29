// docs/14's eleven steps for format 2, in its order. See bundle.hpp for the traps this file
// exists to avoid: narrowing before judging, C++ defaults, the unbound dictionary, and
// allocation.

#include "obduck/display_bundle/bundle.hpp"

#include "pb_decode.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace obduck {
namespace display_bundle {
namespace {

using gauge_ui::DisplayLayout;
using gauge_ui::DisplayProfileId;
using gauge_ui::WidgetKind;

// The model's style, font and unit enums carry display.proto's numbers, so build_layout()
// narrows each one after step 6 has proved it is a value this image supports.
static_assert(static_cast<uint32_t>(gauge_ui::StyleId::ROUNDED_RING) ==
                      obduck_display_GaugeStyle_GAUGE_STYLE_ROUNDED_RING &&
                  gauge_ui::STYLE_ID_LAST == _obduck_display_GaugeStyle_MAX,
              "layout.hpp StyleId and display.proto GaugeStyle differ");
static_assert(static_cast<uint32_t>(gauge_ui::ValueFont::NUNITO_800) ==
                      obduck_display_ValueFont_VALUE_FONT_NUNITO_800 &&
                  gauge_ui::VALUE_FONT_LAST == _obduck_display_ValueFont_MAX,
              "layout.hpp ValueFont and display.proto ValueFont differ");
static_assert(static_cast<uint32_t>(gauge_ui::DisplayUnit::COUNT) ==
                      obduck_display_DisplayUnit_DISPLAY_UNIT_COUNT &&
                  gauge_ui::DISPLAY_UNIT_LAST == _obduck_display_DisplayUnit_MAX,
              "layout.hpp DisplayUnit and display.proto DisplayUnit differ");
static_assert(gauge_ui::WIDGET_FLAGS_ALL ==
                  (obduck_display_WidgetFlag_WIDGET_FLAG_SHOW_VALUE |
                   obduck_display_WidgetFlag_WIDGET_FLAG_SHOW_LABEL |
                   obduck_display_WidgetFlag_WIDGET_FLAG_SHOW_PEAK |
                   obduck_display_WidgetFlag_WIDGET_FLAG_SHOW_LEVEL_BAR) &&
                  _obduck_display_WidgetFlag_MAX == obduck_display_WidgetFlag_WIDGET_FLAG_SHOW_LEVEL_BAR,
              "layout.hpp WIDGET_FLAGS_ALL and display.proto WidgetFlag differ");

const uint8_t EMPTY_INPUT[1] = {0};

constexpr uint32_t MAX_RGB = 0xFFFFFFu;
constexpr uint32_t MAX_NARROW_U8 = 0xFFu;
constexpr uint32_t MAX_NARROW_I16 = 0x7FFFu;
constexpr uint32_t MAX_NARROW_U16 = 0xFFFFu;

// The wire's DisplayProfile 5, the 1.75 inch board, which display.proto names once the board
// is identified (D-100).
constexpr uint32_t WIRE_PROFILE_ROUND_175 = 5;

// docs/14: WidgetV2.param.
constexpr uint32_t STRIP_WINDOW_MIN_S = 10;
constexpr uint32_t STRIP_WINDOW_MAX_S = 300;
constexpr uint32_t GFORCE_TRAIL_MIN = 4;
constexpr uint32_t GFORCE_TRAIL_MAX = 16;

// The tag numbers the wire scan below needs, from schema/display.proto.
constexpr uint32_t BUNDLE_TARGET_HARDWARE = 3;
constexpr uint32_t BUNDLE_VIEWS = 9;
constexpr uint32_t VIEW_NAME = 1;
constexpr uint32_t VIEW_CHANNELS = 3;
constexpr uint32_t CHANNEL_LABEL = 1;
constexpr uint32_t CHANNEL_SIGNAL_NAME = 2;
constexpr uint32_t CHANNEL_SOURCE_UNIT = 3;

constexpr uint32_t WIRE_VARINT = 0;
constexpr uint32_t WIRE_FIXED64 = 1;
constexpr uint32_t WIRE_LENGTH = 2;
constexpr uint32_t WIRE_FIXED32 = 5;

using Message = obduck_display_DisplayBundleV2;
using WireView = obduck_display_ViewV2;
using WireWidget = obduck_display_WidgetV2;
using WireChannel = obduck_display_Channel;

// The number an enum arrived with. nanopb stores whatever number the wire carried, and loading
// a number outside a C enum's range through the enum type is undefined behaviour, so the field
// is read as the integer its storage holds (as provisioning's bundle.cpp does). The bits are
// read as unsigned: a value of 2^31 or more is an unknown value, never a negative one.
template <typename Enum>
uint32_t enum_number(const Enum& field) {
    typename std::underlying_type<Enum>::type number = 0;
    static_assert(sizeof(number) == sizeof(field), "an enum is stored as its underlying type");
    static_assert(sizeof(number) == sizeof(uint32_t), "an enum is 32 bits wide");
    std::memcpy(&number, &field, sizeof(number));
    uint32_t bits = 0;
    std::memcpy(&bits, &number, sizeof(bits));
    return bits;
}

// --- the wire scan ------------------------------------------------------------------------
//
// What nanopb's decode cannot report, read from the bytes after nanopb has accepted them: the
// wire length of each string the rules read. nanopb keeps a NUL inside a string, which a C
// string then hides.
//
// An enum varint wider than 32 bits needs no scan. Every enum in display.proto has no negative
// value, so nanopb generates its fields as UENUM and decodes them through its unsigned path,
// which refuses a varint wider than the field (D-091): the decode fails before this runs.
// tools/tests/test_proto.py fails if an enum in schema/ stops being UENUM, and
// display_bundle_vector_test pins the refusal.
//
// It walks only the fields it needs and skips the rest by wire type. nanopb has already proved
// the structure and the bounds, so a structural failure here is a contradiction and is
// reported as one.

class WireScan {
public:
    WireScan(const uint8_t* data, std::size_t length) : data_(data), end_(length) {}

    bool scan_bundle(WireText& text) {
        uint8_t view_index = 0;
        while (position_ < end_) {
            uint32_t field = 0;
            uint32_t wire = 0;
            if (!tag(field, wire)) {
                return false;
            }
            if (wire == WIRE_LENGTH && field == BUNDLE_TARGET_HARDWARE) {
                if (!string_length(text.hardware)) {
                    return false;
                }
            } else if (wire == WIRE_LENGTH && field == BUNDLE_VIEWS) {
                const uint8_t index = view_index;
                view_index = static_cast<uint8_t>(view_index + 1);
                if (index >= gauge_ui::MAX_VIEWS_PER_LAYOUT) {
                    return false;
                }
                if (!nested([this, &text, index]() { return scan_view(text, index); })) {
                    return false;
                }
            } else if (!skip(wire)) {
                return false;
            }
        }
        return true;
    }

private:
    bool scan_view(WireText& text, uint8_t view) {
        uint8_t channel_index = 0;
        while (position_ < end_) {
            uint32_t field = 0;
            uint32_t wire = 0;
            if (!tag(field, wire)) {
                return false;
            }
            if (wire == WIRE_LENGTH && field == VIEW_NAME) {
                // A repeated occurrence replaces the string, so it replaces the length too.
                if (!string_length(text.view_name[view])) {
                    return false;
                }
            } else if (wire == WIRE_LENGTH && field == VIEW_CHANNELS) {
                const uint8_t index = channel_index;
                channel_index = static_cast<uint8_t>(channel_index + 1);
                if (index >= gauge_ui::MAX_CHANNELS_PER_VIEW) {
                    return false;
                }
                if (!nested([this, &text, view, index]() {
                        return scan_channel(text, view, index);
                    })) {
                    return false;
                }
            } else if (!skip(wire)) {
                return false;
            }
        }
        return true;
    }

    bool scan_channel(WireText& text, uint8_t view, uint8_t channel) {
        while (position_ < end_) {
            uint32_t field = 0;
            uint32_t wire = 0;
            if (!tag(field, wire)) {
                return false;
            }
            bool ok = true;
            if (wire == WIRE_LENGTH && field == CHANNEL_LABEL) {
                ok = string_length(text.label[view][channel]);
            } else if (wire == WIRE_LENGTH && field == CHANNEL_SIGNAL_NAME) {
                ok = string_length(text.signal_name[view][channel]);
            } else if (wire == WIRE_LENGTH && field == CHANNEL_SOURCE_UNIT) {
                ok = string_length(text.source_unit[view][channel]);
            } else {
                ok = skip(wire);
            }
            if (!ok) {
                return false;
            }
        }
        return true;
    }

    // Runs `body` over the length-delimited submessage at the cursor, then resumes after it.
    template <typename Body>
    bool nested(Body body) {
        std::size_t start = 0;
        std::size_t length = 0;
        if (!delimited(start, length)) {
            return false;
        }
        const std::size_t outer_end = end_;
        position_ = start;
        end_ = start + length;
        const bool ok = body();
        position_ = end_;
        end_ = outer_end;
        return ok;
    }

    // Every string nanopb accepted is within a display.options bound, all below 256 bytes.
    bool string_length(uint8_t& out) {
        std::size_t start = 0;
        std::size_t length = 0;
        if (!delimited(start, length) || length > 0xFFu) {
            return false;
        }
        out = static_cast<uint8_t>(length);
        return true;
    }

    bool varint(uint64_t& value) {
        value = 0;
        for (uint32_t shift = 0; shift < 64; shift = shift + 7) {
            if (position_ >= end_) {
                return false;
            }
            const uint8_t byte = data_[position_];
            position_ = position_ + 1;
            value = value | (static_cast<uint64_t>(byte & 0x7Fu) << shift);
            if ((byte & 0x80u) == 0) {
                return true;
            }
        }
        return false;
    }

    bool tag(uint32_t& field, uint32_t& wire) {
        uint64_t value = 0;
        if (!varint(value) || value > 0xFFFFFFFFull) {
            return false;
        }
        field = static_cast<uint32_t>(value >> 3);
        wire = static_cast<uint32_t>(value & 0x07u);
        return field != 0;
    }

    bool delimited(std::size_t& start, std::size_t& length) {
        uint64_t declared = 0;
        if (!varint(declared) || declared > end_ - position_) {
            return false;
        }
        start = position_;
        length = static_cast<std::size_t>(declared);
        position_ = position_ + length;
        return true;
    }

    bool skip(uint32_t wire) {
        uint64_t ignored = 0;
        std::size_t start = 0;
        std::size_t length = 0;
        switch (wire) {
            case WIRE_VARINT:
                return varint(ignored);
            case WIRE_FIXED64:
                return advance(8);
            case WIRE_LENGTH:
                return delimited(start, length);
            case WIRE_FIXED32:
                return advance(4);
            default:
                return false;
        }
    }

    bool advance(std::size_t count) {
        if (count > end_ - position_) {
            return false;
        }
        position_ = position_ + count;
        return true;
    }

    const uint8_t* data_;
    std::size_t end_;
    std::size_t position_ = 0;
};

// --- helpers ------------------------------------------------------------------------------

// A string as the wire carried it: nanopb's bytes, `length` of them, NULs included.
struct WireString {
    const char* bytes;
    std::size_t length;

    bool empty() const {
        return length == 0;
    }

    bool equals(const WireString& other) const {
        return length == other.length && std::memcmp(bytes, other.bytes, length) == 0;
    }

    bool equals(const char* text) const {
        return length == std::strlen(text) && std::memcmp(bytes, text, length) == 0;
    }
};

BundleVerdict refuse(BundleRule rule, uint8_t view = INDEX_NONE, uint8_t widget = INDEX_NONE,
                     uint8_t channel = INDEX_NONE, uint8_t style = INDEX_NONE) {
    BundleVerdict verdict;
    verdict.rule = rule;
    verdict.view_index = view;
    verdict.widget_index = widget;
    verdict.channel_index = channel;
    verdict.style_index = style;
    return verdict;
}

bool all_zero(const uint8_t* bytes, std::size_t length) {
    uint8_t accumulated = 0;
    for (std::size_t index = 0; index < length; index = index + 1) {
        accumulated = static_cast<uint8_t>(accumulated | bytes[index]);
    }
    return accumulated == 0;
}

template <std::size_t N>
bool listed(const uint32_t (&values)[N], uint32_t value) {
    for (std::size_t index = 0; index < N; index = index + 1) {
        if (values[index] == value) {
            return true;
        }
    }
    return false;
}

// Wire WidgetKind 1..9 to the model's DIAL..XY. False for 0 and every unknown value.
bool model_kind(uint32_t wire_kind, WidgetKind& out) {
    switch (wire_kind) {
        case obduck_display_WidgetKind_WIDGET_KIND_DIAL: out = WidgetKind::DIAL; return true;
        case obduck_display_WidgetKind_WIDGET_KIND_NUMBER: out = WidgetKind::NUMBER; return true;
        case obduck_display_WidgetKind_WIDGET_KIND_BAR: out = WidgetKind::BAR; return true;
        case obduck_display_WidgetKind_WIDGET_KIND_LAMP: out = WidgetKind::LAMP; return true;
        case obduck_display_WidgetKind_WIDGET_KIND_DUAL: out = WidgetKind::DUAL; return true;
        case obduck_display_WidgetKind_WIDGET_KIND_COLUMNS: out = WidgetKind::COLUMNS; return true;
        case obduck_display_WidgetKind_WIDGET_KIND_GFORCE: out = WidgetKind::GFORCE; return true;
        case obduck_display_WidgetKind_WIDGET_KIND_STRIP: out = WidgetKind::STRIP; return true;
        case obduck_display_WidgetKind_WIDGET_KIND_XY: out = WidgetKind::XY; return true;
        default: return false;
    }
}

// The kind of a widget step 6 has already accepted.
WidgetKind kind_of(const WireWidget& widget) {
    WidgetKind kind = WidgetKind::NUMBER;
    model_kind(enum_number(widget.kind), kind);
    return kind;
}

bool colors_in_range(const obduck_display_ColorsV2& colors) {
    return colors.background_rgb <= MAX_RGB && colors.foreground_rgb <= MAX_RGB &&
           colors.accent_rgb <= MAX_RGB && colors.muted_rgb <= MAX_RGB &&
           colors.warning_rgb <= MAX_RGB && colors.track_rgb <= MAX_RGB &&
           colors.accent2_rgb <= MAX_RGB;
}

// An implicit-presence float is set when its bits are not +0.0's (docs/14, LAMP_CHANNEL_INVALID).
bool float_set(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits != 0;
}

// "Within the scale" includes both ends. NaN is never within it.
bool within(float value, float minimum, float maximum) {
    return std::isfinite(value) && value >= minimum && value <= maximum;
}

// docs/14, VALUE_TOO_WIDE: the value written as C's printf("%.*f") writes it, with exactly
// `decimals` digits after the point. A negative value keeps its "-" even when it rounds to
// zero; -0.0 is not negative, so it is written as +0.0.
std::size_t value_width(float value, uint32_t decimals) {
    char text[64];
    const double printed = value == 0.0f ? 0.0 : static_cast<double>(value);
    const int written = std::snprintf(text, sizeof(text), "%.*f", static_cast<int>(decimals),
                                      printed);
    // snprintf returns the full length even when it had to cut the text.
    return written < 0 ? static_cast<std::size_t>(-1) : static_cast<std::size_t>(written);
}

bool is_lower_ident_start(char c) {
    return c >= 'a' && c <= 'z';
}

bool is_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

// <ident>, [a-z][a-z0-9_]*, docs/14. A NUL is none of these characters.
bool is_ident(const WireString& text) {
    if (text.empty() || !is_lower_ident_start(text.bytes[0])) {
        return false;
    }
    for (std::size_t index = 1; index < text.length; index = index + 1) {
        const char c = text.bytes[index];
        if (!is_lower_ident_start(c) && !is_digit(c) && c != '_') {
            return false;
        }
    }
    return true;
}

// <unit>, [A-Za-z][A-Za-z0-9_]*, docs/14.
bool is_unit(const WireString& text) {
    if (text.empty() || !is_alpha(text.bytes[0])) {
        return false;
    }
    for (std::size_t index = 1; index < text.length; index = index + 1) {
        const char c = text.bytes[index];
        if (!is_alpha(c) && !is_digit(c) && c != '_') {
            return false;
        }
    }
    return true;
}

// Printable ASCII, 0x20 to 0x7E. A NUL is not printable.
bool is_printable(const WireString& text) {
    for (std::size_t index = 0; index < text.length; index = index + 1) {
        const unsigned char c = static_cast<unsigned char>(text.bytes[index]);
        if (c < 0x20u || c > 0x7Eu) {
            return false;
        }
    }
    return true;
}

template <std::size_t N, std::size_t M>
void copy_text(char (&destination)[N], const char (&source)[M]) {
    static_assert(N == M, "the nanopb bound and the model bound are one number");
    std::memcpy(destination, source, N);
    // nanopb terminates within the array; this keeps that true whatever it was handed.
    destination[N - 1] = '\0';
}

// --- the view's lists ---------------------------------------------------------------------
//
// docs/14: "widget k owns the channels from the running sum of the earlier widgets'
// channel_count, up to its own, cut at the end of the list. A channel that no widget owns is
// not judged until step 7 refuses the counts." The same for reference points. The sums are
// 64-bit, so a count near 2^32 cuts at the end of the list instead of wrapping.

struct Span {
    uint32_t start = 0;
    uint32_t end = 0;
};

struct ViewSpans {
    Span channels[gauge_ui::MAX_WIDGETS_PER_VIEW];
    Span points[gauge_ui::MAX_WIDGETS_PER_VIEW];
};

uint32_t cut(uint64_t position, uint32_t length) {
    return position < length ? static_cast<uint32_t>(position) : length;
}

void spans_of(const WireView& view, ViewSpans& out) {
    uint64_t channel = 0;
    uint64_t point = 0;
    for (pb_size_t index = 0; index < view.widgets_count; index = index + 1) {
        const WireWidget& widget = view.widgets[index];
        out.channels[index].start = cut(channel, view.channels_count);
        channel = channel + widget.channel_count;
        out.channels[index].end = cut(channel, view.channels_count);
        out.points[index].start = cut(point, view.reference_points_count);
        point = point + widget.reference_point_count;
        out.points[index].end = cut(point, view.reference_points_count);
    }
}

// The strings of the channel at `position` in view `view`'s list, as the wire carried them.
struct ChannelText {
    WireString label;
    WireString signal_name;
    WireString source_unit;
};

ChannelText channel_text(const WireChannel& channel, const WireText& text, uint8_t view,
                         uint32_t position) {
    return {{channel.label, text.label[view][position]},
            {channel.signal_name, text.signal_name[view][position]},
            {channel.source_unit, text.source_unit[view][position]}};
}

// --- the steps ----------------------------------------------------------------------------

// 3.
BundleVerdict check_identity(const Message& message, const WireText& text,
                             const BundleExpectation& expected) {
    if (message.target_device_id.size != DEVICE_ID_BYTES ||
        all_zero(message.target_device_id.bytes, DEVICE_ID_BYTES) ||
        message.dictionary_sha256.size != DICTIONARY_SHA256_BYTES) {
        return refuse(BundleRule::ID_INVALID);
    }
    if (expected.device_id == nullptr ||
        std::memcmp(message.target_device_id.bytes, expected.device_id, DEVICE_ID_BYTES) != 0) {
        return refuse(BundleRule::DEVICE_MISMATCH);
    }
    // By its wire bytes: a NUL inside would otherwise let "waveshare-amoled-143\0x" compare
    // equal as a C string.
    const WireString hardware = {message.target_hardware, text.hardware};
    if (expected.hardware == nullptr || !hardware.equals(expected.hardware)) {
        return refuse(BundleRule::HARDWARE_MISMATCH);
    }
    const uint32_t profile = enum_number(message.display_profile);
    if (model_profile(profile) == DisplayProfileId::UNKNOWN) {
        return refuse(BundleRule::PROFILE_UNKNOWN);
    }
    // A panel that did not identify is UNSPECIFIED, which no bundle names: the check is made,
    // never skipped.
    if (expected.stage == BundleStage::INSTALL && profile != expected.panel_profile) {
        return refuse(BundleRule::DISPLAY_PROFILE_MISMATCH);
    }
    return {};
}

// 5.
BundleVerdict check_present(const Message& message) {
    for (pb_size_t index = 0; index < message.styles_count; index = index + 1) {
        if (!message.styles[index].has_colors) {
            return refuse(BundleRule::FIELD_MISSING, INDEX_NONE, INDEX_NONE, INDEX_NONE,
                          static_cast<uint8_t>(index));
        }
    }
    for (pb_size_t view = 0; view < message.views_count; view = view + 1) {
        for (pb_size_t widget = 0; widget < message.views[view].widgets_count;
             widget = widget + 1) {
            if (!message.views[view].widgets[widget].has_bounds) {
                return refuse(BundleRule::FIELD_MISSING, static_cast<uint8_t>(view),
                              static_cast<uint8_t>(widget));
            }
        }
    }
    return {};
}

// 6. Each element's own range rules, then its channels'. The bundle's own fields come between
//    the styles and the views.
BundleVerdict check_ranges(const Message& message) {
    for (pb_size_t index = 0; index < message.styles_count; index = index + 1) {
        const obduck_display_StyleV2& style = message.styles[index];
        const uint8_t position = static_cast<uint8_t>(index);
        if (!listed(SUPPORTED_GAUGE_STYLES, enum_number(style.style))) {
            return refuse(BundleRule::STYLE_UNSUPPORTED, INDEX_NONE, INDEX_NONE, INDEX_NONE,
                          position);
        }
        if (!listed(SUPPORTED_VALUE_FONTS, enum_number(style.value_font))) {
            return refuse(BundleRule::VALUE_FONT_UNSUPPORTED, INDEX_NONE, INDEX_NONE, INDEX_NONE,
                          position);
        }
        if (!colors_in_range(style.colors)) {
            return refuse(BundleRule::STYLE_COLOR_INVALID, INDEX_NONE, INDEX_NONE, INDEX_NONE,
                          position);
        }
    }
    // Judged on the wire's uint32 before it narrows, so 276 is not read as 20.
    if (message.brightness_percent > MAX_NARROW_U8 ||
        !gauge_ui::brightness_percent_valid(static_cast<uint8_t>(message.brightness_percent))) {
        return refuse(BundleRule::BRIGHTNESS_INVALID);
    }
    if (message.default_view_index > MAX_NARROW_U8) {
        return refuse(BundleRule::DEFAULT_VIEW_OUT_OF_RANGE);
    }
    for (pb_size_t view_index = 0; view_index < message.views_count; view_index = view_index + 1) {
        const WireView& view = message.views[view_index];
        ViewSpans spans;
        spans_of(view, spans);
        const uint8_t v = static_cast<uint8_t>(view_index);
        for (pb_size_t widget_index = 0; widget_index < view.widgets_count;
             widget_index = widget_index + 1) {
            const WireWidget& widget = view.widgets[widget_index];
            const uint8_t w = static_cast<uint8_t>(widget_index);
            WidgetKind kind = WidgetKind::NUMBER;
            if (!model_kind(enum_number(widget.kind), kind)) {
                return refuse(BundleRule::WIDGET_KIND_INVALID, v, w);
            }
            if ((widget.flags & ~static_cast<uint32_t>(gauge_ui::WIDGET_FLAGS_ALL)) != 0) {
                return refuse(BundleRule::FLAGS_INVALID, v, w);
            }
            if (widget.style_index > MAX_NARROW_U8) {
                return refuse(BundleRule::STYLE_REFERENCE_OUT_OF_RANGE, v, w);
            }
            if (widget.bounds.x > MAX_NARROW_I16 || widget.bounds.y > MAX_NARROW_I16 ||
                widget.bounds.width > MAX_NARROW_U16 || widget.bounds.height > MAX_NARROW_U16) {
                return refuse(BundleRule::BOUNDS_INVALID, v, w);
            }
            const Span& span = spans.channels[widget_index];
            for (uint32_t position = span.start; position < span.end; position = position + 1) {
                const WireChannel& channel = view.channels[position];
                const uint8_t c = static_cast<uint8_t>(position - span.start);
                if (!listed(SUPPORTED_DISPLAY_UNITS, enum_number(channel.unit))) {
                    return refuse(BundleRule::DISPLAY_UNIT_INVALID, v, w, c);
                }
                if (channel.decimals > MAX_NARROW_U8) {
                    return refuse(BundleRule::DECIMALS_INVALID, v, w, c);
                }
            }
        }
    }
    return {};
}

// 7. A view's two sums come after its widgets: a sum means something only once each count is
//    one its kind takes.
BundleVerdict check_structure(const Message& message, const WireText& text) {
    if (message.views_count == 0) {
        return refuse(BundleRule::VIEW_REQUIRED);
    }
    if (message.default_view_index >= message.views_count) {
        return refuse(BundleRule::DEFAULT_VIEW_OUT_OF_RANGE);
    }
    gauge_ui::PanelExtent panel;
    gauge_ui::panel_extent(model_profile(enum_number(message.display_profile)), panel);
    for (pb_size_t view_index = 0; view_index < message.views_count; view_index = view_index + 1) {
        const WireView& view = message.views[view_index];
        const uint8_t v = static_cast<uint8_t>(view_index);
        // By the wire length: a name of one NUL is not empty, and step 10 refuses it instead.
        if (text.view_name[view_index] == 0) {
            return refuse(BundleRule::VIEW_NAME_REQUIRED, v);
        }
        uint64_t channel_sum = 0;
        uint64_t point_sum = 0;
        for (pb_size_t widget_index = 0; widget_index < view.widgets_count;
             widget_index = widget_index + 1) {
            const WireWidget& widget = view.widgets[widget_index];
            const uint8_t w = static_cast<uint8_t>(widget_index);
            const WidgetKind kind = kind_of(widget);
            if (widget.style_index >= message.styles_count) {
                // Step 6 proved it fits a byte.
                return refuse(BundleRule::STYLE_REFERENCE_OUT_OF_RANGE, v, w, INDEX_NONE,
                              static_cast<uint8_t>(widget.style_index));
            }
            if (widget.channel_count > gauge_ui::MAX_CHANNELS_PER_WIDGET ||
                !gauge_ui::channel_count_valid(kind, static_cast<uint8_t>(widget.channel_count))) {
                return refuse(BundleRule::CHANNEL_COUNT_INVALID, v, w);
            }
            if (widget.reference_point_count != 0 &&
                (kind != WidgetKind::XY ||
                 widget.reference_point_count > gauge_ui::MAX_REFERENCE_POINTS_PER_WIDGET)) {
                return refuse(BundleRule::REFERENCE_COUNT_INVALID, v, w);
            }
            if (widget.bounds.width == 0 || widget.bounds.height == 0) {
                return refuse(BundleRule::BOUNDS_INVALID, v, w);
            }
            if (widget.bounds.x + widget.bounds.width > panel.width ||
                widget.bounds.y + widget.bounds.height > panel.height) {
                return refuse(BundleRule::BOUNDS_OUTSIDE_PANEL, v, w);
            }
            channel_sum = channel_sum + widget.channel_count;
            point_sum = point_sum + widget.reference_point_count;
        }
        if (channel_sum != view.channels_count) {
            return refuse(BundleRule::CHANNELS_MISMATCH, v);
        }
        if (point_sum != view.reference_points_count) {
            return refuse(BundleRule::REFERENCE_POINTS_MISMATCH, v);
        }
    }
    return {};
}

// 8. Each channel.
BundleVerdict check_channel(const WireChannel& channel, const ChannelText& text,
                            WidgetKind kind, const WireChannel& first,
                            const ChannelText& first_text, uint8_t v, uint8_t w, uint8_t c) {
    if (text.signal_name.empty()) {
        return refuse(BundleRule::SIGNAL_NAME_REQUIRED, v, w, c);
    }
    if (text.source_unit.empty()) {
        return refuse(BundleRule::SOURCE_UNIT_REQUIRED, v, w, c);
    }
    if (kind == WidgetKind::LAMP) {
        // The rules below read numeric fields, which this has just found unset.
        if (!text.source_unit.equals("bool") || enum_number(channel.unit) != 0 ||
            float_set(channel.gain) || float_set(channel.offset) || float_set(channel.minimum) ||
            float_set(channel.maximum) || float_set(channel.dirty_epsilon) ||
            channel.decimals != 0 || channel.has_warn_lo || channel.has_warn_hi ||
            channel.has_target || channel.has_origin) {
            return refuse(BundleRule::LAMP_CHANNEL_INVALID, v, w, c);
        }
        return {};
    }
    if (enum_number(channel.unit) == obduck_display_DisplayUnit_DISPLAY_UNIT_UNSPECIFIED) {
        return refuse(BundleRule::DISPLAY_UNIT_REQUIRED, v, w, c);
    }
    if (!std::isfinite(channel.gain) || channel.gain == 0.0f || !std::isfinite(channel.offset)) {
        return refuse(BundleRule::CONVERSION_INVALID, v, w, c);
    }
    const float low = channel.minimum;
    const float high = channel.maximum;
    if (!std::isfinite(low) || !std::isfinite(high) || low >= high) {
        return refuse(BundleRule::SCALE_INVALID, v, w, c);
    }
    if (channel.decimals > gauge_ui::MAX_DECIMALS) {
        return refuse(BundleRule::DECIMALS_INVALID, v, w, c);
    }
    if (value_width(low, channel.decimals) > gauge_ui::MAX_VALUE_CHARS ||
        value_width(high, channel.decimals) > gauge_ui::MAX_VALUE_CHARS) {
        return refuse(BundleRule::VALUE_TOO_WIDE, v, w, c);
    }
    if (!std::isfinite(channel.dirty_epsilon) || channel.dirty_epsilon < 0.0f) {
        return refuse(BundleRule::DIRTY_EPSILON_INVALID, v, w, c);
    }
    const bool thresholds_refused =
        kind == WidgetKind::GFORCE || (kind == WidgetKind::COLUMNS && c != 0);
    if ((channel.has_warn_lo && (!within(channel.warn_lo, low, high) || thresholds_refused)) ||
        (channel.has_warn_hi && (!within(channel.warn_hi, low, high) || thresholds_refused))) {
        return refuse(BundleRule::THRESHOLD_INVALID, v, w, c);
    }
    if (channel.has_warn_lo && channel.has_warn_hi && !(channel.warn_lo < channel.warn_hi)) {
        return refuse(BundleRule::THRESHOLD_INVALID, v, w, c);
    }
    const bool takes_marks =
        kind == WidgetKind::DIAL || kind == WidgetKind::BAR || kind == WidgetKind::DUAL;
    if (channel.has_target && (!within(channel.target, low, high) || !takes_marks)) {
        return refuse(BundleRule::TARGET_INVALID, v, w, c);
    }
    if (channel.has_origin && (!within(channel.origin, low, high) || !takes_marks)) {
        return refuse(BundleRule::ORIGIN_INVALID, v, w, c);
    }
    // Compared as values, as docs/14 states them: -0.0 equals +0.0 here, and step 8 has already
    // refused every NaN.
    if (kind == WidgetKind::COLUMNS && c != 0 &&
        (!text.source_unit.equals(first_text.source_unit) ||
         enum_number(channel.unit) != enum_number(first.unit) || channel.gain != first.gain ||
         channel.offset != first.offset || channel.minimum != first.minimum ||
         channel.maximum != first.maximum || channel.decimals != first.decimals ||
         channel.dirty_epsilon != first.dirty_epsilon)) {
        return refuse(BundleRule::COLUMNS_MISMATCH, v, w, c);
    }
    return {};
}

BundleVerdict check_channels(const Message& message, const WireText& text) {
    for (pb_size_t view_index = 0; view_index < message.views_count; view_index = view_index + 1) {
        const WireView& view = message.views[view_index];
        ViewSpans spans;
        spans_of(view, spans);
        const uint8_t v = static_cast<uint8_t>(view_index);
        for (pb_size_t widget_index = 0; widget_index < view.widgets_count;
             widget_index = widget_index + 1) {
            const WidgetKind kind = kind_of(view.widgets[widget_index]);
            const Span& span = spans.channels[widget_index];
            if (span.start == span.end) {
                continue;
            }
            // A columns widget's channels are compared with its channel 0.
            const WireChannel& first = view.channels[span.start];
            const ChannelText first_text = channel_text(first, text, v, span.start);
            for (uint32_t position = span.start; position < span.end; position = position + 1) {
                const BundleVerdict verdict =
                    check_channel(view.channels[position],
                                  channel_text(view.channels[position], text, v, position), kind,
                                  first, first_text, v, static_cast<uint8_t>(widget_index),
                                  static_cast<uint8_t>(position - span.start));
                if (!verdict.ok()) {
                    return verdict;
                }
            }
        }
    }
    return {};
}

// 9. Each widget. An xy run's x is in channel 0's scale and its y in channel 1's.
BundleVerdict check_widgets(const Message& message) {
    for (pb_size_t view_index = 0; view_index < message.views_count; view_index = view_index + 1) {
        const WireView& view = message.views[view_index];
        ViewSpans spans;
        spans_of(view, spans);
        const uint8_t v = static_cast<uint8_t>(view_index);
        for (pb_size_t widget_index = 0; widget_index < view.widgets_count;
             widget_index = widget_index + 1) {
            const WireWidget& widget = view.widgets[widget_index];
            const uint8_t w = static_cast<uint8_t>(widget_index);
            const WidgetKind kind = kind_of(widget);
            const uint32_t variant_limit =
                kind == WidgetKind::DIAL || kind == WidgetKind::BAR ? 1u : 0u;
            if (widget.variant > variant_limit) {
                return refuse(BundleRule::VARIANT_INVALID, v, w);
            }
            if (widget.param != 0) {
                const bool in_range =
                    (kind == WidgetKind::STRIP && widget.param >= STRIP_WINDOW_MIN_S &&
                     widget.param <= STRIP_WINDOW_MAX_S) ||
                    (kind == WidgetKind::GFORCE && widget.param >= GFORCE_TRAIL_MIN &&
                     widget.param <= GFORCE_TRAIL_MAX);
                if (!in_range) {
                    return refuse(BundleRule::PARAM_INVALID, v, w);
                }
            }
            const Span& points = spans.points[widget_index];
            if (points.start == points.end) {
                continue;
            }
            // Step 7 allowed points only on an xy widget, which has two channels.
            const WireChannel& x_axis = view.channels[spans.channels[widget_index].start];
            const WireChannel& y_axis = view.channels[spans.channels[widget_index].start + 1];
            for (uint32_t position = points.start; position < points.end; position = position + 1) {
                const obduck_display_Point& point = view.reference_points[position];
                if (!within(point.x, x_axis.minimum, x_axis.maximum) ||
                    !within(point.y, y_axis.minimum, y_axis.maximum) ||
                    (position != points.start &&
                     point.x < view.reference_points[position - 1].x)) {
                    return refuse(BundleRule::REFERENCE_RUN_INVALID, v, w);
                }
            }
        }
    }
    return {};
}

// 10. A view's channels, then its name.
BundleVerdict check_text(const Message& message, const WireText& text) {
    for (pb_size_t view_index = 0; view_index < message.views_count; view_index = view_index + 1) {
        const WireView& view = message.views[view_index];
        ViewSpans spans;
        spans_of(view, spans);
        const uint8_t v = static_cast<uint8_t>(view_index);
        for (pb_size_t widget_index = 0; widget_index < view.widgets_count;
             widget_index = widget_index + 1) {
            const Span& span = spans.channels[widget_index];
            for (uint32_t position = span.start; position < span.end; position = position + 1) {
                const ChannelText strings = channel_text(view.channels[position], text, v, position);
                const uint8_t w = static_cast<uint8_t>(widget_index);
                const uint8_t c = static_cast<uint8_t>(position - span.start);
                if (!is_ident(strings.signal_name)) {
                    return refuse(BundleRule::SIGNAL_NAME_INVALID, v, w, c);
                }
                if (!is_unit(strings.source_unit)) {
                    return refuse(BundleRule::SOURCE_UNIT_INVALID, v, w, c);
                }
                if (!is_printable(strings.label)) {
                    return refuse(BundleRule::LABEL_INVALID, v, w, c);
                }
            }
        }
        const WireString name = {view.name, text.view_name[view_index]};
        if (name.empty() || !is_printable(name)) {
            return refuse(BundleRule::VIEW_NAME_INVALID, v);
        }
    }
    return {};
}

// 11, against the PARSED dictionary: the beacon may not have bound it yet. An unknown or
// retired name is accepted; it is UNAVAILABLE at runtime.
BundleVerdict check_dictionary_types(const Message& message,
                                     const gauge_ui::SignalDictionary& dictionary) {
    for (pb_size_t view_index = 0; view_index < message.views_count; view_index = view_index + 1) {
        const WireView& view = message.views[view_index];
        ViewSpans spans;
        spans_of(view, spans);
        for (pb_size_t widget_index = 0; widget_index < view.widgets_count;
             widget_index = widget_index + 1) {
            const WidgetKind kind = kind_of(view.widgets[widget_index]);
            const Span& span = spans.channels[widget_index];
            for (uint32_t position = span.start; position < span.end; position = position + 1) {
                const WireChannel& channel = view.channels[position];
                const uint8_t slot = dictionary.slot_for_name(channel.signal_name);
                const gauge_ui::SignalDescriptor* descriptor = dictionary.descriptor_for_slot(slot);
                if (slot == gauge_ui::SLOT_INVALID || descriptor == nullptr ||
                    descriptor->status != gauge_ui::SignalStatus::ACTIVE) {
                    continue;
                }
                const uint8_t v = static_cast<uint8_t>(view_index);
                const uint8_t w = static_cast<uint8_t>(widget_index);
                const uint8_t c = static_cast<uint8_t>(position - span.start);
                if (descriptor->type != gauge_ui::channel_signal_type(kind)) {
                    return refuse(BundleRule::SIGNAL_TYPE_MISMATCH, v, w, c);
                }
                // Step 10 proved the source unit has no NUL, so the C string is all of it.
                if (std::strcmp(channel.source_unit, descriptor->unit) != 0) {
                    return refuse(BundleRule::SOURCE_UNIT_MISMATCH, v, w, c);
                }
            }
        }
    }
    return {};
}

// --- the model ----------------------------------------------------------------------------

// Every model field, written explicitly. Never the C++ defaults: an omitted proto3 field is 0.
gauge_ui::GaugeColors zero_colors() {
    gauge_ui::GaugeColors colors;
    colors.background_rgb = 0;
    colors.foreground_rgb = 0;
    colors.accent_rgb = 0;
    colors.muted_rgb = 0;
    colors.warning_rgb = 0;
    colors.track_rgb = 0;
    colors.accent2_rgb = 0;
    return colors;
}

gauge_ui::Channel zero_channel() {
    gauge_ui::Channel channel;
    std::memset(channel.label, 0, sizeof(channel.label));
    std::memset(channel.signal_name, 0, sizeof(channel.signal_name));
    std::memset(channel.source_unit, 0, sizeof(channel.source_unit));
    channel.unit = gauge_ui::DisplayUnit::UNSPECIFIED;
    channel.gain = 0.0f;
    channel.offset = 0.0f;
    channel.minimum = 0.0f;
    channel.maximum = 0.0f;
    channel.decimals = 0;
    channel.dirty_epsilon = 0.0f;
    channel.has_warn_lo = false;
    channel.warn_lo = 0.0f;
    channel.has_warn_hi = false;
    channel.warn_hi = 0.0f;
    channel.has_target = false;
    channel.target = 0.0f;
    channel.has_origin = false;
    channel.origin = 0.0f;
    return channel;
}

gauge_ui::Widget zero_widget() {
    gauge_ui::Widget widget;
    widget.kind = WidgetKind::DIAL;
    widget.style_index = 0;
    widget.x = 0;
    widget.y = 0;
    widget.width = 0;
    widget.height = 0;
    widget.channel_count = 0;
    widget.reference_point_count = 0;
    widget.variant = 0;
    widget.flags = 0;
    widget.param = 0;
    return widget;
}

// Assigns the decoded message, which passed every step, to the model. Every value was proved
// to fit, so each cast below narrows a value already known to be in range.
void build_layout(const Message& message, DisplayLayout& layout) {
    layout.display_profile = model_profile(enum_number(message.display_profile));
    layout.follow_group = message.follow_group;
    layout.default_view_index = static_cast<uint8_t>(message.default_view_index);
    layout.brightness_percent = static_cast<uint8_t>(message.brightness_percent);

    layout.style_count = static_cast<uint8_t>(message.styles_count);
    for (std::size_t index = 0; index < gauge_ui::MAX_STYLES_PER_LAYOUT; index = index + 1) {
        gauge_ui::GaugeStyle style;
        style.style = gauge_ui::StyleId::ROUNDED_RING;
        style.value_font = gauge_ui::ValueFont::NUNITO_800;
        style.colors = zero_colors();
        style.light_face = false;
        if (index < message.styles_count) {
            const obduck_display_StyleV2& source = message.styles[index];
            style.style = static_cast<gauge_ui::StyleId>(enum_number(source.style));
            style.value_font = static_cast<gauge_ui::ValueFont>(enum_number(source.value_font));
            style.colors.background_rgb = source.colors.background_rgb;
            style.colors.foreground_rgb = source.colors.foreground_rgb;
            style.colors.accent_rgb = source.colors.accent_rgb;
            style.colors.muted_rgb = source.colors.muted_rgb;
            style.colors.warning_rgb = source.colors.warning_rgb;
            style.colors.track_rgb = source.colors.track_rgb;
            style.colors.accent2_rgb = source.colors.accent2_rgb;
            style.light_face = source.light_face;
        }
        layout.styles[index] = style;
    }

    layout.view_count = static_cast<uint8_t>(message.views_count);
    for (std::size_t view_index = 0; view_index < gauge_ui::MAX_VIEWS_PER_LAYOUT;
         view_index = view_index + 1) {
        gauge_ui::View& view = layout.views[view_index];
        std::memset(view.name, 0, sizeof(view.name));
        view.widget_count = 0;
        view.channel_count = 0;
        view.reference_point_count = 0;
        const bool present = view_index < message.views_count;
        const WireView* source = present ? &message.views[view_index] : nullptr;
        if (present) {
            copy_text(view.name, source->name);
            view.widget_count = static_cast<uint8_t>(source->widgets_count);
            view.channel_count = static_cast<uint8_t>(source->channels_count);
            view.reference_point_count = static_cast<uint8_t>(source->reference_points_count);
        }
        for (std::size_t index = 0; index < gauge_ui::MAX_WIDGETS_PER_VIEW; index = index + 1) {
            gauge_ui::Widget widget = zero_widget();
            if (present && index < view.widget_count) {
                const WireWidget& wire = source->widgets[index];
                widget.kind = kind_of(wire);
                widget.style_index = static_cast<uint8_t>(wire.style_index);
                widget.x = static_cast<int16_t>(wire.bounds.x);
                widget.y = static_cast<int16_t>(wire.bounds.y);
                widget.width = static_cast<uint16_t>(wire.bounds.width);
                widget.height = static_cast<uint16_t>(wire.bounds.height);
                widget.channel_count = static_cast<uint8_t>(wire.channel_count);
                widget.reference_point_count = static_cast<uint8_t>(wire.reference_point_count);
                widget.variant = static_cast<uint8_t>(wire.variant);
                widget.flags = static_cast<uint8_t>(wire.flags);
                widget.param = static_cast<uint16_t>(wire.param);
            }
            view.widgets[index] = widget;
        }
        for (std::size_t index = 0; index < gauge_ui::MAX_CHANNELS_PER_VIEW; index = index + 1) {
            gauge_ui::Channel channel = zero_channel();
            if (present && index < view.channel_count) {
                const WireChannel& wire = source->channels[index];
                copy_text(channel.label, wire.label);
                copy_text(channel.signal_name, wire.signal_name);
                copy_text(channel.source_unit, wire.source_unit);
                channel.unit = static_cast<gauge_ui::DisplayUnit>(enum_number(wire.unit));
                channel.gain = wire.gain;
                channel.offset = wire.offset;
                channel.minimum = wire.minimum;
                channel.maximum = wire.maximum;
                channel.decimals = static_cast<uint8_t>(wire.decimals);
                channel.dirty_epsilon = wire.dirty_epsilon;
                channel.has_warn_lo = wire.has_warn_lo;
                channel.warn_lo = wire.has_warn_lo ? wire.warn_lo : 0.0f;
                channel.has_warn_hi = wire.has_warn_hi;
                channel.warn_hi = wire.has_warn_hi ? wire.warn_hi : 0.0f;
                channel.has_target = wire.has_target;
                channel.target = wire.has_target ? wire.target : 0.0f;
                channel.has_origin = wire.has_origin;
                channel.origin = wire.has_origin ? wire.origin : 0.0f;
            }
            view.channels[index] = channel;
        }
        for (std::size_t index = 0; index < gauge_ui::MAX_REFERENCE_POINTS_PER_VIEW;
             index = index + 1) {
            gauge_ui::ReferencePoint point;
            point.x = 0.0f;
            point.y = 0.0f;
            if (present && index < view.reference_point_count) {
                point.x = source->reference_points[index].x;
                point.y = source->reference_points[index].y;
            }
            view.reference_points[index] = point;
        }
    }
}

}  // namespace

const char* bundle_rule_name(BundleRule rule) {
    switch (rule) {
        case BundleRule::OK: return "OK";
        case BundleRule::DECODE_FAILED: return "DECODE_FAILED";
        case BundleRule::FORMAT_UNSUPPORTED: return "FORMAT_UNSUPPORTED";
        case BundleRule::ID_INVALID: return "ID_INVALID";
        case BundleRule::DEVICE_MISMATCH: return "DEVICE_MISMATCH";
        case BundleRule::HARDWARE_MISMATCH: return "HARDWARE_MISMATCH";
        case BundleRule::PROFILE_UNKNOWN: return "PROFILE_UNKNOWN";
        case BundleRule::DISPLAY_PROFILE_MISMATCH: return "DISPLAY_PROFILE_MISMATCH";
        case BundleRule::DICTIONARY_MISMATCH: return "DICTIONARY_MISMATCH";
        case BundleRule::FIELD_MISSING: return "FIELD_MISSING";
        case BundleRule::STYLE_UNSUPPORTED: return "STYLE_UNSUPPORTED";
        case BundleRule::VALUE_FONT_UNSUPPORTED: return "VALUE_FONT_UNSUPPORTED";
        case BundleRule::STYLE_COLOR_INVALID: return "STYLE_COLOR_INVALID";
        case BundleRule::WIDGET_KIND_INVALID: return "WIDGET_KIND_INVALID";
        case BundleRule::DISPLAY_UNIT_INVALID: return "DISPLAY_UNIT_INVALID";
        case BundleRule::FLAGS_INVALID: return "FLAGS_INVALID";
        case BundleRule::BRIGHTNESS_INVALID: return "BRIGHTNESS_INVALID";
        case BundleRule::DEFAULT_VIEW_OUT_OF_RANGE: return "DEFAULT_VIEW_OUT_OF_RANGE";
        case BundleRule::STYLE_REFERENCE_OUT_OF_RANGE: return "STYLE_REFERENCE_OUT_OF_RANGE";
        case BundleRule::BOUNDS_INVALID: return "BOUNDS_INVALID";
        case BundleRule::DECIMALS_INVALID: return "DECIMALS_INVALID";
        case BundleRule::VIEW_REQUIRED: return "VIEW_REQUIRED";
        case BundleRule::VIEW_NAME_REQUIRED: return "VIEW_NAME_REQUIRED";
        case BundleRule::CHANNEL_COUNT_INVALID: return "CHANNEL_COUNT_INVALID";
        case BundleRule::CHANNELS_MISMATCH: return "CHANNELS_MISMATCH";
        case BundleRule::REFERENCE_COUNT_INVALID: return "REFERENCE_COUNT_INVALID";
        case BundleRule::REFERENCE_POINTS_MISMATCH: return "REFERENCE_POINTS_MISMATCH";
        case BundleRule::BOUNDS_OUTSIDE_PANEL: return "BOUNDS_OUTSIDE_PANEL";
        case BundleRule::SIGNAL_NAME_REQUIRED: return "SIGNAL_NAME_REQUIRED";
        case BundleRule::SOURCE_UNIT_REQUIRED: return "SOURCE_UNIT_REQUIRED";
        case BundleRule::LAMP_CHANNEL_INVALID: return "LAMP_CHANNEL_INVALID";
        case BundleRule::DISPLAY_UNIT_REQUIRED: return "DISPLAY_UNIT_REQUIRED";
        case BundleRule::CONVERSION_INVALID: return "CONVERSION_INVALID";
        case BundleRule::SCALE_INVALID: return "SCALE_INVALID";
        case BundleRule::VALUE_TOO_WIDE: return "VALUE_TOO_WIDE";
        case BundleRule::DIRTY_EPSILON_INVALID: return "DIRTY_EPSILON_INVALID";
        case BundleRule::THRESHOLD_INVALID: return "THRESHOLD_INVALID";
        case BundleRule::TARGET_INVALID: return "TARGET_INVALID";
        case BundleRule::ORIGIN_INVALID: return "ORIGIN_INVALID";
        case BundleRule::COLUMNS_MISMATCH: return "COLUMNS_MISMATCH";
        case BundleRule::VARIANT_INVALID: return "VARIANT_INVALID";
        case BundleRule::PARAM_INVALID: return "PARAM_INVALID";
        case BundleRule::REFERENCE_RUN_INVALID: return "REFERENCE_RUN_INVALID";
        case BundleRule::SIGNAL_NAME_INVALID: return "SIGNAL_NAME_INVALID";
        case BundleRule::SOURCE_UNIT_INVALID: return "SOURCE_UNIT_INVALID";
        case BundleRule::LABEL_INVALID: return "LABEL_INVALID";
        case BundleRule::VIEW_NAME_INVALID: return "VIEW_NAME_INVALID";
        case BundleRule::SIGNAL_TYPE_MISMATCH: return "SIGNAL_TYPE_MISMATCH";
        case BundleRule::SOURCE_UNIT_MISMATCH: return "SOURCE_UNIT_MISMATCH";
        case BundleRule::LAYOUT_INVALID: return "LAYOUT_INVALID";
    }
    return "UNKNOWN";
}

DisplayProfileId model_profile(uint32_t wire_profile) {
    switch (wire_profile) {
        case obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_143_SH8601:
            return DisplayProfileId::WAVESHARE_143_SH8601;
        case obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_143_CO5300:
            return DisplayProfileId::WAVESHARE_143_CO5300;
        case WIRE_PROFILE_ROUND_175:
            return DisplayProfileId::ROUND_175;
        default:
            return DisplayProfileId::UNKNOWN;
    }
}

BundleVerdict check_bundle(const uint8_t* bytes, std::size_t length,
                           const BundleExpectation& expected, DecodedBundle& decoded,
                           DisplayLayout& layout_out) {
    const bool install = expected.stage == BundleStage::INSTALL;
    Message& message = decoded.message;

    // 1. pb_decode() sets every field to its default before it reads, so nothing a previous
    //    bundle left in the caller's storage survives into this one.
    if (bytes == nullptr && length != 0) {
        return refuse(BundleRule::DECODE_FAILED);
    }
    const uint8_t* input = bytes == nullptr ? EMPTY_INPUT : bytes;
    pb_istream_t stream = pb_istream_from_buffer(input, length);
    if (!pb_decode(&stream, obduck_display_DisplayBundleV2_fields, &message)) {
        return refuse(BundleRule::DECODE_FAILED);
    }
    decoded.text = WireText();
    WireScan scan(input, length);
    if (!scan.scan_bundle(decoded.text)) {
        return refuse(BundleRule::DECODE_FAILED);
    }

    // 2. A format 1 bundle decodes as this message - format 1's other fields are unknown or
    //    reserved here - and stops at its format_version.
    if (message.format_version != FORMAT_VERSION ||
        (install && message.format_version != expected.manifest_format_version)) {
        return refuse(BundleRule::FORMAT_UNSUPPORTED);
    }

    // 3.
    BundleVerdict verdict = check_identity(message, decoded.text, expected);
    if (!verdict.ok()) {
        return verdict;
    }

    // 4.
    if (install) {
        const gauge_ui::SignalDictionary* dictionary = expected.dictionary;
        if (dictionary == nullptr || !dictionary->is_parsed() ||
            std::memcmp(dictionary->identity().data(), message.dictionary_sha256.bytes,
                        DICTIONARY_SHA256_BYTES) != 0) {
            return refuse(BundleRule::DICTIONARY_MISMATCH);
        }
    }

    // 5 to 10. A step that passes leaves the next one a bundle it can index.
    verdict = check_present(message);
    if (verdict.ok()) {
        verdict = check_ranges(message);
    }
    if (verdict.ok()) {
        verdict = check_structure(message, decoded.text);
    }
    if (verdict.ok()) {
        verdict = check_channels(message, decoded.text);
    }
    if (verdict.ok()) {
        verdict = check_widgets(message);
    }
    if (verdict.ok()) {
        verdict = check_text(message, decoded.text);
    }
    if (!verdict.ok()) {
        return verdict;
    }

    // 11.
    if (install) {
        verdict = check_dictionary_types(message, *expected.dictionary);
        if (!verdict.ok()) {
            return verdict;
        }
    }

    // Only now is every value known to fit the model's narrower fields.
    build_layout(message, layout_out);
    const gauge_ui::LayoutValidationResult structural = gauge_ui::validate_layout(layout_out);
    if (!structural.ok()) {
        return refuse(BundleRule::LAYOUT_INVALID, structural.view_index, structural.widget_index,
                      structural.channel_index, structural.style_index);
    }
    return {};
}

}  // namespace display_bundle
}  // namespace obduck
