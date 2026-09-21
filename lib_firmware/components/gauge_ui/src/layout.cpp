// Layout is data; these two helpers only fill and copy structs.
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
            return true;
    }
    return false;
}

bool valid_color(uint32_t color) {
    return color <= 0xFFFFFFu;
}

LayoutValidationResult failure(LayoutValidationError error,
                               uint8_t view_index = LAYOUT_INDEX_NONE,
                               uint8_t widget_index = LAYOUT_INDEX_NONE,
                               uint8_t style_index = LAYOUT_INDEX_NONE) {
    LayoutValidationResult result;
    result.error = error;
    result.view_index = view_index;
    result.widget_index = widget_index;
    result.style_index = style_index;
    return result;
}

}  // namespace

bool panel_extent(DisplayProfileId profile, PanelExtent& extent_out) {
    switch (profile) {
        case DisplayProfileId::WAVESHARE_143_SH8601:
        case DisplayProfileId::WAVESHARE_143_CO5300:
            extent_out = {466, 466};
            return true;
        case DisplayProfileId::WAVESHARE_164_CO5300_V1:
        case DisplayProfileId::WAVESHARE_164_CO5300_V2:
            extent_out = {280, 456};
            return true;
        case DisplayProfileId::UNKNOWN:
            break;
    }
    extent_out = {};
    return false;
}

bool View::add(const Widget& widget) {
    if (widget_count >= MAX_WIDGETS_PER_VIEW) {
        return false;
    }
    widgets[widget_count] = widget;
    widget_count++;
    return true;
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
        case LayoutValidationError::VIEW_REQUIRED: return "VIEW_REQUIRED";
        case LayoutValidationError::VIEW_LIMIT_EXCEEDED: return "VIEW_LIMIT_EXCEEDED";
        case LayoutValidationError::DEFAULT_VIEW_OUT_OF_RANGE: return "DEFAULT_VIEW_OUT_OF_RANGE";
        case LayoutValidationError::VIEW_NAME_REQUIRED: return "VIEW_NAME_REQUIRED";
        case LayoutValidationError::VIEW_NAME_NOT_TERMINATED: return "VIEW_NAME_NOT_TERMINATED";
        case LayoutValidationError::WIDGET_LIMIT_EXCEEDED: return "WIDGET_LIMIT_EXCEEDED";
        case LayoutValidationError::WIDGET_KIND_INVALID: return "WIDGET_KIND_INVALID";
        case LayoutValidationError::STYLE_KIND_INVALID: return "STYLE_KIND_INVALID";
        case LayoutValidationError::STYLE_COLOR_INVALID: return "STYLE_COLOR_INVALID";
        case LayoutValidationError::STYLE_REFERENCE_OUT_OF_RANGE: return "STYLE_REFERENCE_OUT_OF_RANGE";
        case LayoutValidationError::STYLE_KIND_MISMATCH: return "STYLE_KIND_MISMATCH";
        case LayoutValidationError::SIGNAL_NAME_REQUIRED: return "SIGNAL_NAME_REQUIRED";
        case LayoutValidationError::SIGNAL_NAME_NOT_TERMINATED: return "SIGNAL_NAME_NOT_TERMINATED";
        case LayoutValidationError::EXPECTED_UNIT_NOT_TERMINATED: return "EXPECTED_UNIT_NOT_TERMINATED";
        case LayoutValidationError::LABEL_NOT_TERMINATED: return "LABEL_NOT_TERMINATED";
        case LayoutValidationError::SCALE_INVALID: return "SCALE_INVALID";
        case LayoutValidationError::DECIMALS_INVALID: return "DECIMALS_INVALID";
        case LayoutValidationError::DIRTY_EPSILON_INVALID: return "DIRTY_EPSILON_INVALID";
        case LayoutValidationError::BOUNDS_INVALID: return "BOUNDS_INVALID";
        case LayoutValidationError::BOUNDS_OUTSIDE_PANEL: return "BOUNDS_OUTSIDE_PANEL";
        case LayoutValidationError::SIGNAL_TYPE_MISMATCH: return "SIGNAL_TYPE_MISMATCH";
        case LayoutValidationError::EXPECTED_UNIT_MISMATCH: return "EXPECTED_UNIT_MISMATCH";
    }
    return "UNKNOWN";
}

LayoutValidationResult validate_layout(const DisplayLayout& layout,
                                       const SignalDictionary* dictionary) {
    PanelExtent panel;
    if (!panel_extent(layout.display_profile, panel)) {
        return failure(LayoutValidationError::PROFILE_UNKNOWN);
    }
    if (layout.style_count > MAX_STYLES_PER_LAYOUT) {
        return failure(LayoutValidationError::STYLE_LIMIT_EXCEEDED);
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

    for (uint8_t style_index = 0; style_index < layout.style_count; style_index++) {
        const GaugeStyle& style = layout.styles[style_index];
        if (!valid_widget_kind(style.kind)) {
            return failure(LayoutValidationError::STYLE_KIND_INVALID, LAYOUT_INDEX_NONE,
                           LAYOUT_INDEX_NONE, style_index);
        }
        const GaugeColors& colors = style.colors;
        if (!valid_color(colors.background_rgb) || !valid_color(colors.foreground_rgb) ||
            !valid_color(colors.accent_rgb) || !valid_color(colors.muted_rgb) ||
            !valid_color(colors.warning_rgb)) {
            return failure(LayoutValidationError::STYLE_COLOR_INVALID, LAYOUT_INDEX_NONE,
                           LAYOUT_INDEX_NONE, style_index);
        }
    }

    const bool check_dictionary = dictionary != nullptr && dictionary->is_renderable();
    for (uint8_t view_index = 0; view_index < layout.view_count; view_index++) {
        const View& view = layout.views[view_index];
        if (view.widget_count > MAX_WIDGETS_PER_VIEW) {
            return failure(LayoutValidationError::WIDGET_LIMIT_EXCEEDED, view_index);
        }
        if (!terminated(view.name)) {
            return failure(LayoutValidationError::VIEW_NAME_NOT_TERMINATED, view_index);
        }
        if (view.name[0] == '\0') {
            return failure(LayoutValidationError::VIEW_NAME_REQUIRED, view_index);
        }

        for (uint8_t widget_index = 0; widget_index < view.widget_count; widget_index++) {
            const Widget& widget = view.widgets[widget_index];
            if (!valid_widget_kind(widget.kind)) {
                return failure(LayoutValidationError::WIDGET_KIND_INVALID, view_index,
                               widget_index);
            }
            if (widget.style_index >= layout.style_count) {
                return failure(LayoutValidationError::STYLE_REFERENCE_OUT_OF_RANGE, view_index,
                               widget_index, widget.style_index);
            }
            if (layout.styles[widget.style_index].kind != widget.kind) {
                return failure(LayoutValidationError::STYLE_KIND_MISMATCH, view_index,
                               widget_index, widget.style_index);
            }
            if (!terminated(widget.signal_name)) {
                return failure(LayoutValidationError::SIGNAL_NAME_NOT_TERMINATED, view_index,
                               widget_index);
            }
            if (widget.signal_name[0] == '\0') {
                return failure(LayoutValidationError::SIGNAL_NAME_REQUIRED, view_index,
                               widget_index);
            }
            if (!terminated(widget.expect_unit)) {
                return failure(LayoutValidationError::EXPECTED_UNIT_NOT_TERMINATED, view_index,
                               widget_index);
            }
            if (!terminated(widget.label)) {
                return failure(LayoutValidationError::LABEL_NOT_TERMINATED, view_index,
                               widget_index);
            }
            if (!std::isfinite(widget.range_min) || !std::isfinite(widget.range_max) ||
                widget.range_min >= widget.range_max) {
                return failure(LayoutValidationError::SCALE_INVALID, view_index, widget_index);
            }
            if (widget.decimals > MAX_DECIMALS) {
                return failure(LayoutValidationError::DECIMALS_INVALID, view_index, widget_index);
            }
            if (!std::isfinite(widget.dirty_epsilon) || widget.dirty_epsilon < 0.0f) {
                return failure(LayoutValidationError::DIRTY_EPSILON_INVALID, view_index,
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

            if (check_dictionary) {
                const uint8_t slot = dictionary->slot_for_name(widget.signal_name);
                const SignalDescriptor* descriptor = dictionary->descriptor_for_slot(slot);
                if (slot == SLOT_INVALID || descriptor == nullptr ||
                    descriptor->status != SignalStatus::ACTIVE) {
                    // Unknown and retired signals are deliberate per-widget degraded states,
                    // not reasons to reject the rest of a layout.
                    continue;
                }
                const SignalType expected_type =
                    widget.kind == WidgetKind::LAMP ? SignalType::BOOL : SignalType::F32;
                if (descriptor->type != expected_type) {
                    return failure(LayoutValidationError::SIGNAL_TYPE_MISMATCH, view_index,
                                   widget_index);
                }
                if (widget.expect_unit[0] != '\0' &&
                    std::strcmp(widget.expect_unit, descriptor->unit) != 0) {
                    return failure(LayoutValidationError::EXPECTED_UNIT_MISMATCH, view_index,
                                   widget_index);
                }
            }
        }
    }
    return {};
}

Widget make_widget(const char* signal_name, WidgetKind kind, float range_min, float range_max) {
    Widget widget;
    widget.kind = kind;
    widget.range_min = range_min;
    widget.range_max = range_max;
    if (signal_name != nullptr) {
        const std::size_t length = std::strlen(signal_name);
        if (length + 1 <= MAX_SIGNAL_NAME_BYTES) {
            std::memcpy(widget.signal_name, signal_name, length + 1);
        }
    }
    return widget;
}

}  // namespace gauge_ui
}  // namespace obduck
