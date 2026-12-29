// Layout is data; these helpers only fill, copy and check structs.
//
// They live in their own translation unit so nothing about constructing a layout is
// entangled with the interpreter that reads one.

#include "obduck/gauge_ui/layout.hpp"

#include <cmath>
#include <cstring>

namespace obduck {
namespace gauge_ui {
namespace {

template <std::size_t N>
bool terminated(const char (&value)[N]) {
    return std::memchr(value, '\0', N) != nullptr;
}

bool valid_widget_kind(WidgetKind kind) {
    switch (kind) {
        case WidgetKind::DIAL:
        case WidgetKind::NUMBER:
        case WidgetKind::BAR:
        case WidgetKind::LAMP:
        case WidgetKind::DUAL:
        case WidgetKind::COLUMNS:
        case WidgetKind::GFORCE:
        case WidgetKind::STRIP:
        case WidgetKind::XY:
            return true;
    }
    return false;
}

bool valid_color(uint32_t color) {
    return color <= 0xFFFFFFu;
}

bool colors_valid(const GaugeColors& colors) {
    return valid_color(colors.background_rgb) && valid_color(colors.foreground_rgb) &&
           valid_color(colors.accent_rgb) && valid_color(colors.muted_rgb) &&
           valid_color(colors.warning_rgb) && valid_color(colors.track_rgb) &&
           valid_color(colors.accent2_rgb);
}

bool float_unset(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits == 0;
}

LayoutValidationResult failure(LayoutValidationError error,
                               uint8_t view_index = LAYOUT_INDEX_NONE,
                               uint8_t widget_index = LAYOUT_INDEX_NONE,
                               uint8_t channel_index = LAYOUT_INDEX_NONE,
                               uint8_t style_index = LAYOUT_INDEX_NONE) {
    LayoutValidationResult result;
    result.error = error;
    result.view_index = view_index;
    result.widget_index = widget_index;
    result.channel_index = channel_index;
    result.style_index = style_index;
    return result;
}

// A lamp channel converts nothing and has no scale: every numeric field is zero and absent.
bool lamp_channel_valid(const Channel& channel) {
    return std::strcmp(channel.source_unit, "bool") == 0 &&
           channel.unit == DisplayUnit::UNSPECIFIED && float_unset(channel.gain) &&
           float_unset(channel.offset) && float_unset(channel.minimum) &&
           float_unset(channel.maximum) && channel.decimals == 0 &&
           float_unset(channel.dirty_epsilon) && !channel.has_warn_lo && !channel.has_warn_hi &&
           !channel.has_target && !channel.has_origin;
}

LayoutValidationResult validate_channel(const Channel& channel, WidgetKind kind, uint8_t view,
                                        uint8_t widget, uint8_t index) {
    if (!terminated(channel.label)) {
        return failure(LayoutValidationError::LABEL_NOT_TERMINATED, view, widget, index);
    }
    if (!terminated(channel.signal_name)) {
        return failure(LayoutValidationError::SIGNAL_NAME_NOT_TERMINATED, view, widget, index);
    }
    if (!terminated(channel.source_unit)) {
        return failure(LayoutValidationError::SOURCE_UNIT_NOT_TERMINATED, view, widget, index);
    }
    if (channel.signal_name[0] == '\0') {
        return failure(LayoutValidationError::SIGNAL_NAME_REQUIRED, view, widget, index);
    }
    if (channel.source_unit[0] == '\0') {
        return failure(LayoutValidationError::SOURCE_UNIT_REQUIRED, view, widget, index);
    }
    if (kind == WidgetKind::LAMP) {
        return lamp_channel_valid(channel)
                   ? LayoutValidationResult()
                   : failure(LayoutValidationError::LAMP_CHANNEL_INVALID, view, widget, index);
    }
    if (static_cast<uint8_t>(channel.unit) > DISPLAY_UNIT_LAST) {
        return failure(LayoutValidationError::DISPLAY_UNIT_INVALID, view, widget, index);
    }
    if (channel.unit == DisplayUnit::UNSPECIFIED) {
        return failure(LayoutValidationError::DISPLAY_UNIT_REQUIRED, view, widget, index);
    }
    if (!std::isfinite(channel.gain) || channel.gain == 0.0f || !std::isfinite(channel.offset)) {
        return failure(LayoutValidationError::CONVERSION_INVALID, view, widget, index);
    }
    if (!std::isfinite(channel.minimum) || !std::isfinite(channel.maximum) ||
        channel.minimum >= channel.maximum) {
        return failure(LayoutValidationError::SCALE_INVALID, view, widget, index);
    }
    if (channel.decimals > MAX_DECIMALS) {
        return failure(LayoutValidationError::DECIMALS_INVALID, view, widget, index);
    }
    if (!std::isfinite(channel.dirty_epsilon) || channel.dirty_epsilon < 0.0f) {
        return failure(LayoutValidationError::DIRTY_EPSILON_INVALID, view, widget, index);
    }
    return {};
}

}  // namespace

bool panel_extent(DisplayProfileId profile, PanelExtent& extent_out) {
    switch (profile) {
        case DisplayProfileId::WAVESHARE_143_SH8601:
        case DisplayProfileId::WAVESHARE_143_CO5300:
        case DisplayProfileId::ROUND_175:
            extent_out = {466, 466};
            return true;
        case DisplayProfileId::UNKNOWN:
            break;
    }
    extent_out = {};
    return false;
}

const char* display_unit_text(DisplayUnit unit) {
    switch (unit) {
        case DisplayUnit::UNSPECIFIED: return "";
        case DisplayUnit::BAR: return "bar";
        case DisplayUnit::PSI: return "psi";
        case DisplayUnit::KPA: return "kPa";
        case DisplayUnit::DEGC: return "\xC2\xB0" "C";
        case DisplayUnit::DEGF: return "\xC2\xB0" "F";
        case DisplayUnit::KPH: return "km/h";
        case DisplayUnit::MPH: return "mph";
        case DisplayUnit::RPM: return "rpm";
        case DisplayUnit::PCT: return "%";
        case DisplayUnit::V: return "V";
        case DisplayUnit::AFR: return "AFR";
        case DisplayUnit::LAMBDA: return "lambda";
        case DisplayUnit::G: return "g";
        case DisplayUnit::COUNT: return "";
    }
    return "";
}

bool channel_count_valid(WidgetKind kind, uint8_t count) {
    switch (kind) {
        case WidgetKind::DIAL:
        case WidgetKind::NUMBER:
        case WidgetKind::BAR:
        case WidgetKind::STRIP:
        case WidgetKind::LAMP:
            return count == 1;
        case WidgetKind::DUAL:
        case WidgetKind::GFORCE:
        case WidgetKind::XY:
            return count == 2;
        case WidgetKind::COLUMNS:
            return count >= 2 && count <= MAX_CHANNELS_PER_WIDGET;
    }
    return false;
}

SignalType channel_signal_type(WidgetKind kind) {
    return kind == WidgetKind::LAMP ? SignalType::BOOL : SignalType::F32;
}

bool View::add(const Widget& widget, const Channel* widget_channels, uint8_t count,
               const ReferencePoint* points, uint8_t point_count) {
    if (widget_count >= MAX_WIDGETS_PER_VIEW ||
        static_cast<std::size_t>(channel_count) + count > MAX_CHANNELS_PER_VIEW ||
        static_cast<std::size_t>(reference_point_count) + point_count >
            MAX_REFERENCE_POINTS_PER_VIEW ||
        (count != 0 && widget_channels == nullptr) || (point_count != 0 && points == nullptr)) {
        return false;
    }
    Widget& added = widgets[widget_count];
    added = widget;
    added.channel_count = count;
    added.reference_point_count = point_count;
    widget_count++;
    for (uint8_t index = 0; index < count; index++) {
        channels[channel_count++] = widget_channels[index];
    }
    for (uint8_t index = 0; index < point_count; index++) {
        reference_points[reference_point_count++] = points[index];
    }
    return true;
}

uint8_t View::first_channel(uint8_t widget_index) const {
    uint32_t sum = 0;
    for (uint8_t index = 0; index < widget_index && index < MAX_WIDGETS_PER_VIEW; index++) {
        sum += widgets[index].channel_count;
    }
    return sum > 0xFFu ? 0xFFu : static_cast<uint8_t>(sum);
}

uint8_t View::first_reference_point(uint8_t widget_index) const {
    uint32_t sum = 0;
    for (uint8_t index = 0; index < widget_index && index < MAX_WIDGETS_PER_VIEW; index++) {
        sum += widgets[index].reference_point_count;
    }
    return sum > 0xFFu ? 0xFFu : static_cast<uint8_t>(sum);
}

const Channel* View::channel(uint8_t widget_index, uint8_t channel_index) const {
    if (widget_index >= widget_count || widget_index >= MAX_WIDGETS_PER_VIEW ||
        channel_index >= widgets[widget_index].channel_count) {
        return nullptr;
    }
    const uint32_t position = static_cast<uint32_t>(first_channel(widget_index)) + channel_index;
    if (position >= channel_count || position >= MAX_CHANNELS_PER_VIEW) {
        return nullptr;
    }
    return &channels[position];
}

bool DisplayLayout::add_style(const GaugeStyle& style) {
    if (style_count >= MAX_STYLES_PER_LAYOUT) {
        return false;
    }
    styles[style_count++] = style;
    return true;
}

bool DisplayLayout::add_view(const View& view) {
    if (view_count >= MAX_VIEWS_PER_LAYOUT) {
        return false;
    }
    views[view_count++] = view;
    return true;
}

const char* layout_validation_error_name(LayoutValidationError error) {
    switch (error) {
        case LayoutValidationError::OK: return "OK";
        case LayoutValidationError::PROFILE_UNKNOWN: return "PROFILE_UNKNOWN";
        case LayoutValidationError::STYLE_LIMIT_EXCEEDED: return "STYLE_LIMIT_EXCEEDED";
        case LayoutValidationError::STYLE_UNSUPPORTED: return "STYLE_UNSUPPORTED";
        case LayoutValidationError::VALUE_FONT_UNSUPPORTED: return "VALUE_FONT_UNSUPPORTED";
        case LayoutValidationError::STYLE_COLOR_INVALID: return "STYLE_COLOR_INVALID";
        case LayoutValidationError::BRIGHTNESS_INVALID: return "BRIGHTNESS_INVALID";
        case LayoutValidationError::VIEW_REQUIRED: return "VIEW_REQUIRED";
        case LayoutValidationError::VIEW_LIMIT_EXCEEDED: return "VIEW_LIMIT_EXCEEDED";
        case LayoutValidationError::DEFAULT_VIEW_OUT_OF_RANGE: return "DEFAULT_VIEW_OUT_OF_RANGE";
        case LayoutValidationError::VIEW_NAME_NOT_TERMINATED: return "VIEW_NAME_NOT_TERMINATED";
        case LayoutValidationError::VIEW_NAME_REQUIRED: return "VIEW_NAME_REQUIRED";
        case LayoutValidationError::WIDGET_LIMIT_EXCEEDED: return "WIDGET_LIMIT_EXCEEDED";
        case LayoutValidationError::WIDGET_KIND_INVALID: return "WIDGET_KIND_INVALID";
        case LayoutValidationError::FLAGS_INVALID: return "FLAGS_INVALID";
        case LayoutValidationError::STYLE_REFERENCE_OUT_OF_RANGE: return "STYLE_REFERENCE_OUT_OF_RANGE";
        case LayoutValidationError::CHANNEL_COUNT_INVALID: return "CHANNEL_COUNT_INVALID";
        case LayoutValidationError::REFERENCE_COUNT_INVALID: return "REFERENCE_COUNT_INVALID";
        case LayoutValidationError::BOUNDS_INVALID: return "BOUNDS_INVALID";
        case LayoutValidationError::BOUNDS_OUTSIDE_PANEL: return "BOUNDS_OUTSIDE_PANEL";
        case LayoutValidationError::CHANNELS_MISMATCH: return "CHANNELS_MISMATCH";
        case LayoutValidationError::REFERENCE_POINTS_MISMATCH: return "REFERENCE_POINTS_MISMATCH";
        case LayoutValidationError::LABEL_NOT_TERMINATED: return "LABEL_NOT_TERMINATED";
        case LayoutValidationError::SIGNAL_NAME_NOT_TERMINATED: return "SIGNAL_NAME_NOT_TERMINATED";
        case LayoutValidationError::SOURCE_UNIT_NOT_TERMINATED: return "SOURCE_UNIT_NOT_TERMINATED";
        case LayoutValidationError::SIGNAL_NAME_REQUIRED: return "SIGNAL_NAME_REQUIRED";
        case LayoutValidationError::SOURCE_UNIT_REQUIRED: return "SOURCE_UNIT_REQUIRED";
        case LayoutValidationError::LAMP_CHANNEL_INVALID: return "LAMP_CHANNEL_INVALID";
        case LayoutValidationError::DISPLAY_UNIT_INVALID: return "DISPLAY_UNIT_INVALID";
        case LayoutValidationError::DISPLAY_UNIT_REQUIRED: return "DISPLAY_UNIT_REQUIRED";
        case LayoutValidationError::CONVERSION_INVALID: return "CONVERSION_INVALID";
        case LayoutValidationError::SCALE_INVALID: return "SCALE_INVALID";
        case LayoutValidationError::DECIMALS_INVALID: return "DECIMALS_INVALID";
        case LayoutValidationError::DIRTY_EPSILON_INVALID: return "DIRTY_EPSILON_INVALID";
    }
    return "UNKNOWN";
}

LayoutValidationResult validate_layout(const DisplayLayout& layout) {
    PanelExtent panel;
    if (!panel_extent(layout.display_profile, panel)) {
        return failure(LayoutValidationError::PROFILE_UNKNOWN);
    }
    if (layout.style_count > MAX_STYLES_PER_LAYOUT) {
        return failure(LayoutValidationError::STYLE_LIMIT_EXCEEDED);
    }
    for (uint8_t style_index = 0; style_index < layout.style_count; style_index++) {
        const GaugeStyle& style = layout.styles[style_index];
        const uint8_t style_number = static_cast<uint8_t>(style.style);
        const uint8_t font_number = static_cast<uint8_t>(style.value_font);
        if (style_number == 0 || style_number > STYLE_ID_LAST) {
            return failure(LayoutValidationError::STYLE_UNSUPPORTED, LAYOUT_INDEX_NONE,
                           LAYOUT_INDEX_NONE, LAYOUT_INDEX_NONE, style_index);
        }
        if (font_number == 0 || font_number > VALUE_FONT_LAST) {
            return failure(LayoutValidationError::VALUE_FONT_UNSUPPORTED, LAYOUT_INDEX_NONE,
                           LAYOUT_INDEX_NONE, LAYOUT_INDEX_NONE, style_index);
        }
        if (!colors_valid(style.colors)) {
            return failure(LayoutValidationError::STYLE_COLOR_INVALID, LAYOUT_INDEX_NONE,
                           LAYOUT_INDEX_NONE, LAYOUT_INDEX_NONE, style_index);
        }
    }
    if (!brightness_percent_valid(layout.brightness_percent)) {
        return failure(LayoutValidationError::BRIGHTNESS_INVALID);
    }
    if (layout.view_count == 0) {
        return failure(LayoutValidationError::VIEW_REQUIRED);
    }
    if (layout.view_count > MAX_VIEWS_PER_LAYOUT) {
        return failure(LayoutValidationError::VIEW_LIMIT_EXCEEDED);
    }
    if (layout.default_view_index >= layout.view_count) {
        return failure(LayoutValidationError::DEFAULT_VIEW_OUT_OF_RANGE);
    }

    for (uint8_t view_index = 0; view_index < layout.view_count; view_index++) {
        const View& view = layout.views[view_index];
        if (view.widget_count > MAX_WIDGETS_PER_VIEW ||
            view.channel_count > MAX_CHANNELS_PER_VIEW ||
            view.reference_point_count > MAX_REFERENCE_POINTS_PER_VIEW) {
            return failure(LayoutValidationError::WIDGET_LIMIT_EXCEEDED, view_index);
        }
        if (!terminated(view.name)) {
            return failure(LayoutValidationError::VIEW_NAME_NOT_TERMINATED, view_index);
        }
        if (view.name[0] == '\0') {
            return failure(LayoutValidationError::VIEW_NAME_REQUIRED, view_index);
        }

        uint32_t channel_sum = 0;
        uint32_t point_sum = 0;
        for (uint8_t widget_index = 0; widget_index < view.widget_count; widget_index++) {
            const Widget& widget = view.widgets[widget_index];
            if (!valid_widget_kind(widget.kind)) {
                return failure(LayoutValidationError::WIDGET_KIND_INVALID, view_index,
                               widget_index);
            }
            if ((widget.flags & ~WIDGET_FLAGS_ALL) != 0) {
                return failure(LayoutValidationError::FLAGS_INVALID, view_index, widget_index);
            }
            if (widget.style_index >= layout.style_count) {
                return failure(LayoutValidationError::STYLE_REFERENCE_OUT_OF_RANGE, view_index,
                               widget_index, LAYOUT_INDEX_NONE, widget.style_index);
            }
            if (!channel_count_valid(widget.kind, widget.channel_count)) {
                return failure(LayoutValidationError::CHANNEL_COUNT_INVALID, view_index,
                               widget_index);
            }
            if (widget.reference_point_count != 0 &&
                (widget.kind != WidgetKind::XY ||
                 widget.reference_point_count > MAX_REFERENCE_POINTS_PER_WIDGET)) {
                return failure(LayoutValidationError::REFERENCE_COUNT_INVALID, view_index,
                               widget_index);
            }
            if (widget.x < 0 || widget.y < 0 || widget.width == 0 || widget.height == 0) {
                return failure(LayoutValidationError::BOUNDS_INVALID, view_index, widget_index);
            }
            const uint32_t right = static_cast<uint32_t>(widget.x) + widget.width;
            const uint32_t bottom = static_cast<uint32_t>(widget.y) + widget.height;
            if (right > panel.width || bottom > panel.height) {
                return failure(LayoutValidationError::BOUNDS_OUTSIDE_PANEL, view_index,
                               widget_index);
            }
            channel_sum += widget.channel_count;
            point_sum += widget.reference_point_count;
        }
        if (channel_sum != view.channel_count) {
            return failure(LayoutValidationError::CHANNELS_MISMATCH, view_index);
        }
        if (point_sum != view.reference_point_count) {
            return failure(LayoutValidationError::REFERENCE_POINTS_MISMATCH, view_index);
        }

        // The counts add up, so every channel has exactly one widget.
        uint8_t position = 0;
        for (uint8_t widget_index = 0; widget_index < view.widget_count; widget_index++) {
            const Widget& widget = view.widgets[widget_index];
            for (uint8_t index = 0; index < widget.channel_count; index++) {
                const LayoutValidationResult channel = validate_channel(
                    view.channels[position], widget.kind, view_index, widget_index, index);
                if (!channel.ok()) {
                    return channel;
                }
                position++;
            }
        }
    }
    return {};
}

OneChannelWidget make_widget(const char* signal_name, const char* source_unit, WidgetKind kind,
                             float minimum, float maximum) {
    OneChannelWidget entry;
    entry.widget.kind = kind;
    entry.widget.flags = WIDGET_FLAG_SHOW_VALUE | WIDGET_FLAG_SHOW_LABEL;
    entry.widget.channel_count = 1;
    Channel& channel = entry.channel;
    if (signal_name != nullptr) {
        const std::size_t length = std::strlen(signal_name);
        if (length + 1 <= MAX_SIGNAL_NAME_BYTES) {
            std::memcpy(channel.signal_name, signal_name, length + 1);
        }
    }
    if (kind == WidgetKind::LAMP) {
        source_unit = "bool";
        channel.unit = DisplayUnit::UNSPECIFIED;
        channel.gain = 0.0f;
        channel.minimum = 0.0f;
        channel.maximum = 0.0f;
    } else {
        channel.unit = DisplayUnit::COUNT;
        channel.minimum = minimum;
        channel.maximum = maximum;
    }
    if (source_unit != nullptr) {
        const std::size_t length = std::strlen(source_unit);
        if (length + 1 <= MAX_UNIT_BYTES) {
            std::memcpy(channel.source_unit, source_unit, length + 1);
        }
    }
    return entry;
}

bool add_widget(View& view, const OneChannelWidget& entry) {
    return view.add(entry.widget, &entry.channel, 1);
}

}  // namespace gauge_ui
}  // namespace obduck
