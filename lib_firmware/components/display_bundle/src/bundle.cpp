// docs/14's nine steps, in its order. See bundle.hpp for the three traps this file exists to
// avoid: C++ defaults, the unbound dictionary, and allocation.

#include "obduck/display_bundle/bundle.hpp"

#include "pb_decode.h"

#include <cmath>
#include <cstring>
#include <type_traits>

namespace obduck {
namespace display_bundle {
namespace {

using gauge_ui::DisplayLayout;
using gauge_ui::DisplayProfileId;
using gauge_ui::GaugeStyle;
using gauge_ui::LayoutValidationError;
using gauge_ui::WidgetKind;

const uint8_t EMPTY_INPUT[1] = {0};

constexpr uint32_t MAX_RGB = 0xFFFFFFu;
constexpr uint32_t MAX_NARROW_U8 = 0xFFu;
constexpr uint32_t MAX_NARROW_I16 = 0x7FFFu;
constexpr uint32_t MAX_NARROW_U16 = 0xFFFFu;

// The tag numbers the wire scan below needs, from schema/display.proto.
constexpr uint32_t BUNDLE_TARGET_HARDWARE = 3;
constexpr uint32_t BUNDLE_DISPLAY_PROFILE = 4;
constexpr uint32_t BUNDLE_STYLES = 8;
constexpr uint32_t BUNDLE_VIEWS = 9;
constexpr uint32_t STYLE_KIND = 1;
constexpr uint32_t VIEW_NAME = 1;
constexpr uint32_t VIEW_WIDGETS = 2;
constexpr uint32_t WIDGET_KIND = 1;
constexpr uint32_t WIDGET_LABEL = 3;
constexpr uint32_t WIDGET_SIGNAL = 4;
constexpr uint32_t BINDING_SIGNAL_NAME = 1;
constexpr uint32_t BINDING_EXPECTED_UNIT = 2;

constexpr uint32_t WIRE_VARINT = 0;
constexpr uint32_t WIRE_FIXED64 = 1;
constexpr uint32_t WIRE_LENGTH = 2;
constexpr uint32_t WIRE_FIXED32 = 5;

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
// Two things nanopb's decode cannot report, read from the bytes after nanopb has accepted them:
//
//   - An enum varint wider than 32 bits. nanopb truncates it to its low 32 bits (its issue 97
//     compatibility rule), so widget kind 2^32 + 1 would read back as a dial. docs/14 makes any
//     value wider than 32 bits a decode failure.
//   - A NUL byte inside a string, which nanopb keeps and which a C string then hides.
//
// It walks only the fields it needs and skips the rest by wire type. nanopb has already proved
// the structure, so a structural failure here is a contradiction and is reported as one.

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
            if (wire == WIRE_VARINT && field == BUNDLE_DISPLAY_PROFILE) {
                if (!enum_varint()) {
                    return false;
                }
            } else if (wire == WIRE_LENGTH && field == BUNDLE_TARGET_HARDWARE) {
                std::size_t start = 0;
                std::size_t length = 0;
                if (!delimited(start, length)) {
                    return false;
                }
                text.hardware_has_nul = has_nul(start, length);
            } else if (wire == WIRE_LENGTH && field == BUNDLE_STYLES) {
                if (!nested([this]() { return scan_style(); })) {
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
    bool scan_style() {
        while (position_ < end_) {
            uint32_t field = 0;
            uint32_t wire = 0;
            if (!tag(field, wire)) {
                return false;
            }
            if (wire == WIRE_VARINT && field == STYLE_KIND) {
                if (!enum_varint()) {
                    return false;
                }
            } else if (!skip(wire)) {
                return false;
            }
        }
        return true;
    }

    bool scan_view(WireText& text, uint8_t view) {
        uint8_t widget_index = 0;
        while (position_ < end_) {
            uint32_t field = 0;
            uint32_t wire = 0;
            if (!tag(field, wire)) {
                return false;
            }
            if (wire == WIRE_LENGTH && field == VIEW_NAME) {
                std::size_t start = 0;
                std::size_t length = 0;
                if (!delimited(start, length)) {
                    return false;
                }
                // A repeated occurrence replaces the string, so it replaces the bit too.
                set_bit(text.view_name_has_nul, view, has_nul(start, length));
            } else if (wire == WIRE_LENGTH && field == VIEW_WIDGETS) {
                const uint8_t index = widget_index;
                widget_index = static_cast<uint8_t>(widget_index + 1);
                if (index >= gauge_ui::MAX_WIDGETS_PER_VIEW) {
                    return false;
                }
                if (!nested([this, &text, view, index]() {
                        return scan_widget(text, view, index);
                    })) {
                    return false;
                }
            } else if (!skip(wire)) {
                return false;
            }
        }
        return true;
    }

    bool scan_widget(WireText& text, uint8_t view, uint8_t widget) {
        while (position_ < end_) {
            uint32_t field = 0;
            uint32_t wire = 0;
            if (!tag(field, wire)) {
                return false;
            }
            if (wire == WIRE_VARINT && field == WIDGET_KIND) {
                if (!enum_varint()) {
                    return false;
                }
            } else if (wire == WIRE_LENGTH && field == WIDGET_LABEL) {
                std::size_t start = 0;
                std::size_t length = 0;
                if (!delimited(start, length)) {
                    return false;
                }
                set_bit(text.label_has_nul[view], widget, has_nul(start, length));
            } else if (wire == WIRE_LENGTH && field == WIDGET_SIGNAL) {
                if (!nested([this, &text, view, widget]() {
                        return scan_binding(text, view, widget);
                    })) {
                    return false;
                }
            } else if (!skip(wire)) {
                return false;
            }
        }
        return true;
    }

    bool scan_binding(WireText& text, uint8_t view, uint8_t widget) {
        while (position_ < end_) {
            uint32_t field = 0;
            uint32_t wire = 0;
            if (!tag(field, wire)) {
                return false;
            }
            if (wire == WIRE_LENGTH &&
                (field == BINDING_SIGNAL_NAME || field == BINDING_EXPECTED_UNIT)) {
                std::size_t start = 0;
                std::size_t length = 0;
                if (!delimited(start, length)) {
                    return false;
                }
                uint8_t* bits = field == BINDING_SIGNAL_NAME ? &text.signal_name_has_nul[view]
                                                             : &text.expected_unit_has_nul[view];
                set_bit(*bits, widget, has_nul(start, length));
            } else if (!skip(wire)) {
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

    bool enum_varint() {
        uint64_t value = 0;
        return varint(value) && value <= 0xFFFFFFFFull;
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

    bool has_nul(std::size_t start, std::size_t length) const {
        return length != 0 && std::memchr(data_ + start, '\0', length) != nullptr;
    }

    static void set_bit(uint8_t& bits, uint8_t index, bool value) {
        const uint8_t mask = static_cast<uint8_t>(1u << index);
        bits = value ? static_cast<uint8_t>(bits | mask) : static_cast<uint8_t>(bits & ~mask);
    }

    const uint8_t* data_;
    std::size_t end_;
    std::size_t position_ = 0;
};

bool bit(uint8_t bits, uint8_t index) {
    return (bits & (1u << index)) != 0;
}

// --- helpers ------------------------------------------------------------------------------

BundleVerdict refuse(BundleRule rule, uint8_t view = INDEX_NONE, uint8_t widget = INDEX_NONE,
                     uint8_t style = INDEX_NONE) {
    BundleVerdict verdict;
    verdict.rule = rule;
    verdict.view_index = view;
    verdict.widget_index = widget;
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

// Wire WidgetKind 1..4 to the model's DIAL..LAMP. False for 0 and every unknown value.
bool model_kind(uint32_t wire_kind, WidgetKind& out) {
    switch (wire_kind) {
        case obduck_display_WidgetKind_WIDGET_KIND_DIAL: out = WidgetKind::DIAL; return true;
        case obduck_display_WidgetKind_WIDGET_KIND_NUMBER: out = WidgetKind::NUMBER; return true;
        case obduck_display_WidgetKind_WIDGET_KIND_BAR: out = WidgetKind::BAR; return true;
        case obduck_display_WidgetKind_WIDGET_KIND_LAMP: out = WidgetKind::LAMP; return true;
        default: return false;
    }
}

bool colors_in_range(const obduck_display_Colors& colors) {
    return colors.background_rgb <= MAX_RGB && colors.foreground_rgb <= MAX_RGB &&
           colors.accent_rgb <= MAX_RGB && colors.muted_rgb <= MAX_RGB &&
           colors.warning_rgb <= MAX_RGB;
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

// <ident>, [a-z][a-z0-9_]*, docs/14.
bool is_ident(const char* text) {
    if (!is_lower_ident_start(text[0])) {
        return false;
    }
    for (std::size_t index = 1; text[index] != '\0'; index = index + 1) {
        const char c = text[index];
        if (!is_lower_ident_start(c) && !is_digit(c) && c != '_') {
            return false;
        }
    }
    return true;
}

// <unit>, [A-Za-z][A-Za-z0-9_]*, docs/14.
bool is_unit(const char* text) {
    if (!is_alpha(text[0])) {
        return false;
    }
    for (std::size_t index = 1; text[index] != '\0'; index = index + 1) {
        const char c = text[index];
        if (!is_alpha(c) && !is_digit(c) && c != '_') {
            return false;
        }
    }
    return true;
}

// Printable ASCII, 0x20 to 0x7E.
bool is_printable(const char* text) {
    for (std::size_t index = 0; text[index] != '\0'; index = index + 1) {
        const unsigned char c = static_cast<unsigned char>(text[index]);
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

// Every model field, written explicitly. Never the C++ defaults: an omitted proto3 field is 0.
gauge_ui::GaugeColors zero_colors() {
    gauge_ui::GaugeColors colors;
    colors.background_rgb = 0;
    colors.foreground_rgb = 0;
    colors.accent_rgb = 0;
    colors.muted_rgb = 0;
    colors.warning_rgb = 0;
    return colors;
}

GaugeStyle zero_style() {
    GaugeStyle style;
    style.kind = WidgetKind::DIAL;
    style.colors = zero_colors();
    return style;
}

gauge_ui::Widget zero_widget() {
    gauge_ui::Widget widget;
    std::memset(widget.signal_name, 0, sizeof(widget.signal_name));
    std::memset(widget.expect_unit, 0, sizeof(widget.expect_unit));
    std::memset(widget.label, 0, sizeof(widget.label));
    widget.kind = WidgetKind::DIAL;
    widget.style_index = 0;
    widget.range_min = 0.0f;
    widget.range_max = 0.0f;
    widget.decimals = 0;
    widget.dirty_epsilon = 0.0f;
    widget.x = 0;
    widget.y = 0;
    widget.width = 0;
    widget.height = 0;
    return widget;
}

// Assigns the decoded, range-checked message to the model. Every value was proved to fit in
// step 6, so each cast below narrows a value already known to be in range.
void build_layout(const obduck_display_DisplayBundle& message, DisplayLayout& layout) {
    layout.display_profile = model_profile(enum_number(message.display_profile));
    layout.follow_group = message.follow_group;
    layout.default_view_index = static_cast<uint8_t>(message.default_view_index);

    layout.style_count = static_cast<uint8_t>(message.styles_count);
    for (std::size_t index = 0; index < gauge_ui::MAX_STYLES_PER_LAYOUT; index = index + 1) {
        GaugeStyle style = zero_style();
        if (index < message.styles_count) {
            const obduck_display_Style& source = message.styles[index];
            model_kind(enum_number(source.kind), style.kind);
            style.colors.background_rgb = source.colors.background_rgb;
            style.colors.foreground_rgb = source.colors.foreground_rgb;
            style.colors.accent_rgb = source.colors.accent_rgb;
            style.colors.muted_rgb = source.colors.muted_rgb;
            style.colors.warning_rgb = source.colors.warning_rgb;
        }
        layout.styles[index] = style;
    }

    layout.view_count = static_cast<uint8_t>(message.views_count);
    for (std::size_t view_index = 0; view_index < gauge_ui::MAX_VIEWS_PER_LAYOUT;
         view_index = view_index + 1) {
        gauge_ui::View& view = layout.views[view_index];
        std::memset(view.name, 0, sizeof(view.name));
        view.widget_count = 0;
        const bool present = view_index < message.views_count;
        if (present) {
            copy_text(view.name, message.views[view_index].name);
            view.widget_count = static_cast<uint8_t>(message.views[view_index].widgets_count);
        }
        for (std::size_t widget_index = 0; widget_index < gauge_ui::MAX_WIDGETS_PER_VIEW;
             widget_index = widget_index + 1) {
            gauge_ui::Widget widget = zero_widget();
            if (present && widget_index < view.widget_count) {
                const obduck_display_Widget& source =
                    message.views[view_index].widgets[widget_index];
                copy_text(widget.signal_name, source.signal.signal_name);
                copy_text(widget.expect_unit, source.signal.expected_unit);
                copy_text(widget.label, source.label);
                model_kind(enum_number(source.kind), widget.kind);
                widget.style_index = static_cast<uint8_t>(source.style_index);
                widget.range_min = source.scale.minimum;
                widget.range_max = source.scale.maximum;
                widget.decimals = static_cast<uint8_t>(source.scale.decimals);
                widget.dirty_epsilon = source.scale.dirty_epsilon;
                widget.x = static_cast<int16_t>(source.bounds.x);
                widget.y = static_cast<int16_t>(source.bounds.y);
                widget.width = static_cast<uint16_t>(source.bounds.width);
                widget.height = static_cast<uint16_t>(source.bounds.height);
            }
            view.widgets[widget_index] = widget;
        }
    }
}

BundleRule layout_rule(LayoutValidationError error) {
    switch (error) {
        case LayoutValidationError::OK: return BundleRule::OK;
        case LayoutValidationError::PROFILE_UNKNOWN: return BundleRule::PROFILE_UNKNOWN;
        case LayoutValidationError::VIEW_REQUIRED: return BundleRule::VIEW_REQUIRED;
        case LayoutValidationError::DEFAULT_VIEW_OUT_OF_RANGE:
            return BundleRule::DEFAULT_VIEW_OUT_OF_RANGE;
        case LayoutValidationError::VIEW_NAME_REQUIRED: return BundleRule::VIEW_NAME_REQUIRED;
        case LayoutValidationError::WIDGET_KIND_INVALID: return BundleRule::WIDGET_KIND_INVALID;
        case LayoutValidationError::STYLE_KIND_INVALID: return BundleRule::STYLE_KIND_INVALID;
        case LayoutValidationError::STYLE_COLOR_INVALID: return BundleRule::STYLE_COLOR_INVALID;
        case LayoutValidationError::STYLE_REFERENCE_OUT_OF_RANGE:
            return BundleRule::STYLE_REFERENCE_OUT_OF_RANGE;
        case LayoutValidationError::STYLE_KIND_MISMATCH: return BundleRule::STYLE_KIND_MISMATCH;
        case LayoutValidationError::SIGNAL_NAME_REQUIRED: return BundleRule::SIGNAL_NAME_REQUIRED;
        case LayoutValidationError::SCALE_INVALID: return BundleRule::SCALE_INVALID;
        case LayoutValidationError::DECIMALS_INVALID: return BundleRule::DECIMALS_INVALID;
        case LayoutValidationError::DIRTY_EPSILON_INVALID:
            return BundleRule::DIRTY_EPSILON_INVALID;
        case LayoutValidationError::BOUNDS_INVALID: return BundleRule::BOUNDS_INVALID;
        case LayoutValidationError::BOUNDS_OUTSIDE_PANEL: return BundleRule::BOUNDS_OUTSIDE_PANEL;
        case LayoutValidationError::SIGNAL_TYPE_MISMATCH: return BundleRule::SIGNAL_TYPE_MISMATCH;
        case LayoutValidationError::EXPECTED_UNIT_MISMATCH:
            return BundleRule::EXPECTED_UNIT_MISMATCH;
        default: return BundleRule::LAYOUT_INVALID;
    }
}

// --- the steps ----------------------------------------------------------------------------

BundleVerdict check_identity(const obduck_display_DisplayBundle& message, const WireText& text,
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
    // A NUL inside the string would otherwise let "waveshare-amoled-143\0x" compare equal.
    if (text.hardware_has_nul || expected.hardware == nullptr ||
        std::strcmp(message.target_hardware, expected.hardware) != 0) {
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

BundleVerdict check_present(const obduck_display_DisplayBundle& message) {
    for (pb_size_t index = 0; index < message.styles_count; index = index + 1) {
        if (!message.styles[index].has_colors) {
            return refuse(BundleRule::FIELD_MISSING, INDEX_NONE, INDEX_NONE,
                          static_cast<uint8_t>(index));
        }
    }
    for (pb_size_t view = 0; view < message.views_count; view = view + 1) {
        for (pb_size_t widget = 0; widget < message.views[view].widgets_count;
             widget = widget + 1) {
            const obduck_display_Widget& source = message.views[view].widgets[widget];
            if (!source.has_signal || !source.has_scale || !source.has_bounds) {
                return refuse(BundleRule::FIELD_MISSING, static_cast<uint8_t>(view),
                              static_cast<uint8_t>(widget));
            }
        }
    }
    return {};
}

BundleVerdict check_ranges(const obduck_display_DisplayBundle& message) {
    for (pb_size_t index = 0; index < message.styles_count; index = index + 1) {
        const obduck_display_Style& style = message.styles[index];
        WidgetKind kind = WidgetKind::DIAL;
        const uint8_t position = static_cast<uint8_t>(index);
        if (!model_kind(enum_number(style.kind), kind)) {
            return refuse(BundleRule::STYLE_KIND_INVALID, INDEX_NONE, INDEX_NONE, position);
        }
        if (!colors_in_range(style.colors)) {
            return refuse(BundleRule::STYLE_COLOR_INVALID, INDEX_NONE, INDEX_NONE, position);
        }
    }
    if (message.default_view_index > MAX_NARROW_U8) {
        return refuse(BundleRule::DEFAULT_VIEW_OUT_OF_RANGE);
    }
    for (pb_size_t view = 0; view < message.views_count; view = view + 1) {
        for (pb_size_t widget = 0; widget < message.views[view].widgets_count;
             widget = widget + 1) {
            const obduck_display_Widget& source = message.views[view].widgets[widget];
            const uint8_t v = static_cast<uint8_t>(view);
            const uint8_t w = static_cast<uint8_t>(widget);
            WidgetKind kind = WidgetKind::DIAL;
            if (!model_kind(enum_number(source.kind), kind)) {
                return refuse(BundleRule::WIDGET_KIND_INVALID, v, w);
            }
            if (source.style_index > MAX_NARROW_U8) {
                return refuse(BundleRule::STYLE_REFERENCE_OUT_OF_RANGE, v, w);
            }
            if (source.scale.decimals > MAX_NARROW_U8) {
                return refuse(BundleRule::DECIMALS_INVALID, v, w);
            }
            if (source.bounds.x > MAX_NARROW_I16 || source.bounds.y > MAX_NARROW_I16 ||
                source.bounds.width > MAX_NARROW_U16 || source.bounds.height > MAX_NARROW_U16) {
                return refuse(BundleRule::BOUNDS_INVALID, v, w);
            }
        }
    }
    return {};
}

BundleVerdict check_text(const DisplayLayout& layout, const obduck_display_DisplayBundle& message,
                         const WireText& text) {
    // Rule by rule: every widget's signal name before any expected unit, and so on.
    for (uint8_t view = 0; view < layout.view_count; view = view + 1) {
        for (uint8_t widget = 0; widget < layout.views[view].widget_count; widget = widget + 1) {
            if (bit(text.signal_name_has_nul[view], widget) ||
                !is_ident(layout.views[view].widgets[widget].signal_name)) {
                return refuse(BundleRule::SIGNAL_NAME_INVALID, view, widget);
            }
        }
    }
    for (uint8_t view = 0; view < layout.view_count; view = view + 1) {
        for (uint8_t widget = 0; widget < layout.views[view].widget_count; widget = widget + 1) {
            const char* unit = layout.views[view].widgets[widget].expect_unit;
            if (bit(text.expected_unit_has_nul[view], widget) ||
                (unit[0] != '\0' && !is_unit(unit))) {
                return refuse(BundleRule::EXPECTED_UNIT_INVALID, view, widget);
            }
        }
    }
    for (uint8_t view = 0; view < layout.view_count; view = view + 1) {
        for (uint8_t widget = 0; widget < layout.views[view].widget_count; widget = widget + 1) {
            if (bit(text.label_has_nul[view], widget) ||
                !is_printable(layout.views[view].widgets[widget].label)) {
                return refuse(BundleRule::LABEL_INVALID, view, widget);
            }
        }
    }
    for (uint8_t view = 0; view < layout.view_count; view = view + 1) {
        if (bit(text.view_name_has_nul, view) || !is_printable(layout.views[view].name)) {
            return refuse(BundleRule::VIEW_NAME_INVALID, view);
        }
    }
    if (text.hardware_has_nul || message.target_hardware[0] == '\0' ||
        !is_printable(message.target_hardware)) {
        return refuse(BundleRule::HARDWARE_INVALID);
    }
    return {};
}

// Step 9, against the PARSED dictionary: the beacon may not have bound it yet, and
// validate_layout() checks nothing about types or units until it has.
BundleVerdict check_dictionary_types(const DisplayLayout& layout,
                                     const gauge_ui::SignalDictionary& dictionary) {
    for (uint8_t view = 0; view < layout.view_count; view = view + 1) {
        for (uint8_t widget = 0; widget < layout.views[view].widget_count; widget = widget + 1) {
            const gauge_ui::Widget& entry = layout.views[view].widgets[widget];
            const uint8_t slot = dictionary.slot_for_name(entry.signal_name);
            const gauge_ui::SignalDescriptor* descriptor = dictionary.descriptor_for_slot(slot);
            // Unknown and retired names are accepted: they degrade one widget at runtime.
            if (slot == gauge_ui::SLOT_INVALID || descriptor == nullptr ||
                descriptor->status != gauge_ui::SignalStatus::ACTIVE) {
                continue;
            }
            const gauge_ui::SignalType wanted = entry.kind == WidgetKind::LAMP
                                                    ? gauge_ui::SignalType::BOOL
                                                    : gauge_ui::SignalType::F32;
            if (descriptor->type != wanted) {
                return refuse(BundleRule::SIGNAL_TYPE_MISMATCH, view, widget);
            }
            if (entry.expect_unit[0] != '\0' &&
                std::strcmp(entry.expect_unit, descriptor->unit) != 0) {
                return refuse(BundleRule::EXPECTED_UNIT_MISMATCH, view, widget);
            }
        }
    }
    return {};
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
        case BundleRule::VIEW_REQUIRED: return "VIEW_REQUIRED";
        case BundleRule::DEFAULT_VIEW_OUT_OF_RANGE: return "DEFAULT_VIEW_OUT_OF_RANGE";
        case BundleRule::VIEW_NAME_REQUIRED: return "VIEW_NAME_REQUIRED";
        case BundleRule::WIDGET_KIND_INVALID: return "WIDGET_KIND_INVALID";
        case BundleRule::STYLE_KIND_INVALID: return "STYLE_KIND_INVALID";
        case BundleRule::STYLE_COLOR_INVALID: return "STYLE_COLOR_INVALID";
        case BundleRule::STYLE_REFERENCE_OUT_OF_RANGE: return "STYLE_REFERENCE_OUT_OF_RANGE";
        case BundleRule::STYLE_KIND_MISMATCH: return "STYLE_KIND_MISMATCH";
        case BundleRule::SIGNAL_NAME_REQUIRED: return "SIGNAL_NAME_REQUIRED";
        case BundleRule::SCALE_INVALID: return "SCALE_INVALID";
        case BundleRule::DECIMALS_INVALID: return "DECIMALS_INVALID";
        case BundleRule::DIRTY_EPSILON_INVALID: return "DIRTY_EPSILON_INVALID";
        case BundleRule::BOUNDS_INVALID: return "BOUNDS_INVALID";
        case BundleRule::BOUNDS_OUTSIDE_PANEL: return "BOUNDS_OUTSIDE_PANEL";
        case BundleRule::LAYOUT_INVALID: return "LAYOUT_INVALID";
        case BundleRule::SIGNAL_NAME_INVALID: return "SIGNAL_NAME_INVALID";
        case BundleRule::EXPECTED_UNIT_INVALID: return "EXPECTED_UNIT_INVALID";
        case BundleRule::LABEL_INVALID: return "LABEL_INVALID";
        case BundleRule::VIEW_NAME_INVALID: return "VIEW_NAME_INVALID";
        case BundleRule::HARDWARE_INVALID: return "HARDWARE_INVALID";
        case BundleRule::SIGNAL_TYPE_MISMATCH: return "SIGNAL_TYPE_MISMATCH";
        case BundleRule::EXPECTED_UNIT_MISMATCH: return "EXPECTED_UNIT_MISMATCH";
    }
    return "UNKNOWN";
}

DisplayProfileId model_profile(uint32_t wire_profile) {
    switch (wire_profile) {
        case obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_143_SH8601:
            return DisplayProfileId::WAVESHARE_143_SH8601;
        case obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_143_CO5300:
            return DisplayProfileId::WAVESHARE_143_CO5300;
        case obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1:
            return DisplayProfileId::WAVESHARE_164_CO5300_V1;
        case obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2:
            return DisplayProfileId::WAVESHARE_164_CO5300_V2;
        default:
            return DisplayProfileId::UNKNOWN;
    }
}

BundleVerdict check_bundle(const uint8_t* bytes, std::size_t length,
                           const BundleExpectation& expected, DecodedBundle& decoded,
                           DisplayLayout& layout_out) {
    const bool install = expected.stage == BundleStage::INSTALL;
    obduck_display_DisplayBundle& message = decoded.message;

    // 1. pb_decode() sets every field to its default before it reads, so nothing a previous
    //    bundle left in the caller's storage survives into this one.
    if (bytes == nullptr && length != 0) {
        return refuse(BundleRule::DECODE_FAILED);
    }
    const uint8_t* input = bytes == nullptr ? EMPTY_INPUT : bytes;
    pb_istream_t stream = pb_istream_from_buffer(input, length);
    if (!pb_decode(&stream, obduck_display_DisplayBundle_fields, &message)) {
        return refuse(BundleRule::DECODE_FAILED);
    }
    decoded.text = WireText();
    WireScan scan(input, length);
    if (!scan.scan_bundle(decoded.text)) {
        return refuse(BundleRule::DECODE_FAILED);
    }

    // 2.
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

    // 5.
    verdict = check_present(message);
    if (!verdict.ok()) {
        return verdict;
    }

    // 6. Only now is every value known to fit the model's narrower fields.
    verdict = check_ranges(message);
    if (!verdict.ok()) {
        return verdict;
    }
    build_layout(message, layout_out);

    // 7. Without its dictionary check: step 9 is the install path's own.
    const gauge_ui::LayoutValidationResult structural = gauge_ui::validate_layout(layout_out);
    if (!structural.ok()) {
        return refuse(layout_rule(structural.error), structural.view_index,
                      structural.widget_index, structural.style_index);
    }

    // 8.
    verdict = check_text(layout_out, message, decoded.text);
    if (!verdict.ok()) {
        return verdict;
    }

    // 9.
    if (install) {
        return check_dictionary_types(layout_out, *expected.dictionary);
    }
    return {};
}

}  // namespace display_bundle
}  // namespace obduck
