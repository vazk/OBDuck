#include "obduck/gauge_ui/interpreter.hpp"

#include <cmath>
#include <cstring>

namespace obduck {
namespace gauge_ui {
namespace {

// The single place a non-value is produced. Everything that is not WidgetState::VALUE goes
// through here, so "a widget that is not showing a value carries no number" is one line
// rather than a rule five branches have to remember.
void write_no_value(WidgetRender& render, WidgetState state, uint16_t age_ms) {
    render.state = state;
    render.value = NAN;
    render.age_ms = age_ms;
}

bool values_differ(float previous, float current, float epsilon) {
    if (std::isnan(previous) != std::isnan(current)) {
        return true;
    }
    if (std::isnan(previous) && std::isnan(current)) {
        return false;
    }
    const float difference = std::fabs(previous - current);
    if (epsilon <= 0.0f) {
        return difference != 0.0f;
    }
    return difference >= epsilon;
}

}  // namespace

const char* widget_state_name(WidgetState state) {
    switch (state) {
        case WidgetState::VALUE:
            return "VALUE";
        case WidgetState::NO_DATA:
            return "NO_DATA";
        case WidgetState::UNAVAILABLE:
            return "UNAVAILABLE";
        case WidgetState::BLOCKED:
            return "BLOCKED";
    }
    return "UNKNOWN";
}

const char* screen_state_name(ScreenState state) {
    switch (state) {
        case ScreenState::OK:
            return "OK";
        case ScreenState::DEGRADED:
            return "DEGRADED";
        case ScreenState::DICTIONARY_UPDATING:
            return "DICTIONARY_UPDATING";
        case ScreenState::INCOMPATIBLE:
            return "INCOMPATIBLE";
        case ScreenState::WAITING_FOR_VEHICLE:
            return "WAITING_FOR_VEHICLE";
        case ScreenState::NO_SIGNAL:
            return "NO_SIGNAL";
    }
    return "UNKNOWN";
}

std::size_t RenderPlan::dirty_count() const {
    std::size_t count = 0;
    for (std::size_t index = 0; index < widget_count; index++) {
        if (widgets[index].dirty) {
            count++;
        }
    }
    return count;
}

LayoutValidationResult LayoutInterpreter::set_view(const View& view) {
    if (view.widget_count > MAX_WIDGETS_PER_VIEW) {
        LayoutValidationResult result;
        result.error = LayoutValidationError::WIDGET_LIMIT_EXCEEDED;
        return result;
    }
    has_layout_ = false;
    current_view_index_ = 0;
    view_ = view;
    invalidate();
    resolve();
    return {};
}

LayoutValidationResult LayoutInterpreter::set_layout(const DisplayLayout& layout) {
    const LayoutValidationResult validation = validate_layout(layout);
    if (!validation.ok()) {
        return validation;
    }
    layout_ = layout;
    has_layout_ = true;
    current_view_index_ = layout_.default_view_index;
    view_ = layout_.views[current_view_index_];
    invalidate();
    resolve();
    return validation;
}

bool LayoutInterpreter::select_view(uint8_t view_index) {
    if (!has_layout_ || view_index >= layout_.view_count) {
        return false;
    }
    if (view_index == current_view_index_) {
        return true;
    }
    current_view_index_ = view_index;
    view_ = layout_.views[current_view_index_];
    invalidate();
    resolve();
    return true;
}

bool LayoutInterpreter::next_view() {
    if (!has_layout_ || layout_.view_count == 0) {
        return false;
    }
    return select_view(static_cast<uint8_t>((current_view_index_ + 1u) % layout_.view_count));
}

bool LayoutInterpreter::previous_view() {
    if (!has_layout_ || layout_.view_count == 0) {
        return false;
    }
    const uint8_t previous = current_view_index_ == 0
                                 ? static_cast<uint8_t>(layout_.view_count - 1u)
                                 : static_cast<uint8_t>(current_view_index_ - 1u);
    return select_view(previous);
}

const GaugeStyle* LayoutInterpreter::style_for_widget(uint8_t widget_index) const {
    if (!has_layout_ || widget_index >= view_.widget_count) {
        return nullptr;
    }
    const uint8_t style_index = view_.widgets[widget_index].style_index;
    if (style_index >= layout_.style_count) {
        return nullptr;
    }
    return &layout_.styles[style_index];
}

void LayoutInterpreter::set_dictionary(const SignalDictionary* dictionary) {
    dictionary_ = dictionary;
    invalidate();
    resolve();
}

void LayoutInterpreter::set_incompatible(bool incompatible) {
    if (incompatible_ == incompatible) {
        return;
    }
    incompatible_ = incompatible;
    invalidate();
    resolve();
}

void LayoutInterpreter::set_pixel_shift(int8_t shift_x, int8_t shift_y) {
    shift_x_ = shift_x;
    shift_y_ = shift_y;
}

void LayoutInterpreter::invalidate() {
    have_previous_ = false;
}

void LayoutInterpreter::resolve() {
    for (std::size_t index = 0; index < MAX_WIDGETS_PER_VIEW; index++) {
        resolved_slot_[index] = SLOT_INVALID;
    }

    // Invariant 1. Without a dictionary bound to an authenticated identity there is nothing
    // to resolve against, and guessing is the failure this whole indirection exists to
    // prevent.
    if (incompatible_ || dictionary_ == nullptr || !dictionary_->is_renderable()) {
        return;
    }

    for (std::size_t index = 0; index < view_.widget_count; index++) {
        const Widget& widget = view_.widgets[index];

        // Invariant 8: by name, through the dictionary. A signal that did not exist when
        // this firmware was built resolves here exactly like one that did, because nothing
        // in this loop knows what the build-time dictionary contained.
        const uint8_t slot = dictionary_->slot_for_name(widget.signal_name);
        if (slot == SLOT_INVALID) {
            continue;
        }
        const SignalDescriptor* descriptor = dictionary_->descriptor_for_slot(slot);
        if (descriptor == nullptr || descriptor->status != SignalStatus::ACTIVE) {
            continue;
        }

        // Gauge kind is part of meaning, not presentation. A boolean lamp may not consume
        // an arbitrary float, and a numeric gauge may not turn a boolean into a believable
        // measurement even if a malformed in-memory layout bypassed activation validation.
        const SignalType expected_type =
            widget.kind == WidgetKind::LAMP ? SignalType::BOOL : SignalType::F32;
        if (descriptor->type != expected_type) {
            continue;
        }

        // A widget that declares the unit it was drawn for and gets a different one is a
        // wrong-units gauge. Refuse it.
        if (widget.expect_unit[0] != '\0' &&
            std::strcmp(widget.expect_unit, descriptor->unit) != 0) {
            continue;
        }

        resolved_slot_[index] = slot;
    }
}

std::size_t LayoutInterpreter::resolved_widget_count() const {
    std::size_t count = 0;
    for (std::size_t index = 0; index < view_.widget_count; index++) {
        if (resolved_slot_[index] != SLOT_INVALID) {
            count++;
        }
    }
    return count;
}

void LayoutInterpreter::evaluate(const SignalSnapshot& snapshot, uint32_t now_ms,
                                 RenderPlan& plan_out) {
    plan_out = RenderPlan();
    plan_out.widget_count = view_.widget_count;
    plan_out.shift_x = shift_x_;
    plan_out.shift_y = shift_y_;

    const bool shift_moved =
        !have_previous_ || previous_shift_x_ != shift_x_ || previous_shift_y_ != shift_y_;

    const bool renderable = !incompatible_ && dictionary_ != nullptr && dictionary_->is_renderable();

    // Anything that is not a live value makes the screen degraded, whether it is an
    // unresolved name or a stale group. docs/09-versioning.md asks for a persistent badge
    // when part of a view is not working, and "part of it is blank because the PID stopped
    // answering" is exactly that from the driver's seat.
    bool any_not_value = false;

    for (std::size_t index = 0; index < view_.widget_count; index++) {
        const Widget& widget = view_.widgets[index];
        WidgetRender& render = plan_out.widgets[index];
        render.label = widget.label;
        render.decimals = widget.decimals;
        render.unit = "";
        const GaugeStyle* style = style_for_widget(static_cast<uint8_t>(index));
        render.colors = style == nullptr ? GaugeColors() : style->colors;

        if (!renderable) {
            // Invariant 1, screen wide. No unit, no value, no last reading.
            write_no_value(render, WidgetState::BLOCKED, AGE_MS_STALE_UNKNOWN);
        } else {
            const uint8_t slot = resolved_slot_[index];
            if (slot == SLOT_INVALID) {
                write_no_value(render, WidgetState::UNAVAILABLE, AGE_MS_STALE_UNKNOWN);
            } else {
                const SignalDescriptor* descriptor = dictionary_->descriptor_for_slot(slot);
                // resolve() already proved this is an active slot; a null here would mean
                // the dictionary changed without a re-resolve, which set_dictionary()
                // makes impossible.
                if (descriptor == nullptr) {
                    write_no_value(render, WidgetState::UNAVAILABLE, AGE_MS_STALE_UNKNOWN);
                } else {
                    render.unit = descriptor->unit;
                    const uint16_t age =
                        snapshot.effective_age_ms(descriptor->group_index, now_ms);

                    // INVARIANT 2. Per acquisition group, against this signal's own
                    // declared max_age_ms. Not per frame.
                    const bool stale = snapshot.group_is_stale(descriptor->group_index,
                                                               descriptor->max_age_ms, now_ms);
                    const bool have_value = snapshot.has_value_for_slot(slot);
                    const float value = snapshot.value_for_slot(slot);

                    if (stale || !have_value || std::isnan(value)) {
                        write_no_value(render, WidgetState::NO_DATA, age);
                    } else {
                        render.state = WidgetState::VALUE;
                        render.value = value;
                        render.age_ms = age;
                    }
                }
            }
        }

        if (render.state != WidgetState::VALUE) {
            any_not_value = true;
        }

        const bool state_changed =
            !have_previous_ || previous_state_[index] != render.state;
        const bool value_changed =
            !have_previous_ ||
            values_differ(previous_value_[index], render.value, widget.dirty_epsilon);
        render.dirty = shift_moved || state_changed || value_changed;

        // These arrays describe what the device was last told to PAINT, not merely what the
        // interpreter last evaluated. Updating them for a skipped sub-epsilon change would
        // let many small steps drift arbitrarily far from the value still on screen.
        if (render.dirty) {
            previous_state_[index] = render.state;
            previous_value_[index] = render.value;
        }
    }

    if (incompatible_) {
        plan_out.screen = ScreenState::INCOMPATIBLE;
    } else if (!renderable) {
        plan_out.screen = ScreenState::DICTIONARY_UPDATING;
    } else if (!snapshot.has_seen_frame()) {
        plan_out.screen = ScreenState::WAITING_FOR_VEHICLE;
    } else if (snapshot.elapsed_since_frame_ms(now_ms) > frame_timeout_ms_) {
        plan_out.screen = ScreenState::NO_SIGNAL;
    } else if (any_not_value) {
        plan_out.screen = ScreenState::DEGRADED;
    } else {
        plan_out.screen = ScreenState::OK;
    }

    previous_shift_x_ = shift_x_;
    previous_shift_y_ = shift_y_;
    have_previous_ = true;
}

}  // namespace gauge_ui
}  // namespace obduck
