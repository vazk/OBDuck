#include "obduck/gauge_ui/interpreter.hpp"

#include <cmath>
#include <cstring>

namespace obduck {
namespace gauge_ui {
namespace {

// One channel read from the snapshot, before a widget combines its channels.
struct Reading {
    WidgetState state = WidgetState::BLOCKED;
    // NaN unless state == VALUE.
    float value = NAN;
    uint16_t age_ms = AGE_MS_STALE_UNKNOWN;
};

// A widget set_view() was handed without its channels reads this instead, so nothing below
// reads past the view's list.
const Channel NO_CHANNEL;

// The single place a channel's reading is produced. Everything that is not WidgetState::VALUE
// leaves value NaN, so "a channel that is not showing a value carries no number" is one
// function rather than a rule five branches have to remember.
Reading read_channel(const SignalDictionary* dictionary, uint8_t slot, WidgetKind kind,
                     const Channel& channel, const SignalSnapshot& snapshot, uint32_t now_ms) {
    Reading reading;
    if (dictionary == nullptr) {
        // Invariant 1, screen wide. No unit, no value, no last reading.
        reading.state = WidgetState::BLOCKED;
        return reading;
    }
    if (slot == SLOT_INVALID) {
        reading.state = WidgetState::UNAVAILABLE;
        return reading;
    }
    const SignalDescriptor* descriptor = dictionary->descriptor_for_slot(slot);
    // resolve() already proved this is an active slot; a null here would mean the dictionary
    // changed without a re-resolve, which set_dictionary() makes impossible.
    if (descriptor == nullptr) {
        reading.state = WidgetState::UNAVAILABLE;
        return reading;
    }
    reading.age_ms = snapshot.effective_age_ms(descriptor->group_index, now_ms);

    // INVARIANT 2. Per acquisition group, against the smallest max_age_ms its members declare,
    // so a stale group blanks every member together (D-084). Not per frame.
    const float value = display_value(kind, channel, snapshot.value_for_slot(slot));

    // A conversion that overflows is no more a reading than a stale value.
    if (!snapshot.slot_is_fresh(*dictionary, slot, now_ms) || !std::isfinite(value)) {
        reading.state = WidgetState::NO_DATA;
        return reading;
    }
    reading.state = WidgetState::VALUE;
    reading.value = value;
    return reading;
}

// The more severe of two states. The enum is ordered by severity.
WidgetState more_severe(WidgetState a, WidgetState b) {
    return static_cast<uint8_t>(a) >= static_cast<uint8_t>(b) ? a : b;
}

// gforce and xy show one reading of two channels: a dot, a trace point. Half of one is not a
// reading, so either channel short of VALUE takes both down (D-100).
bool reads_as_one(WidgetKind kind) {
    return kind == WidgetKind::GFORCE || kind == WidgetKind::XY;
}

// lamp and gforce have no thresholds (docs/14 refuses them there).
bool has_thresholds(WidgetKind kind) {
    return kind != WidgetKind::LAMP && kind != WidgetKind::GFORCE;
}

// Peak hold is dial's, number's and strip's, when the user asked to see it.
bool keeps_peak(const Widget& widget) {
    const bool kind_keeps = widget.kind == WidgetKind::DIAL || widget.kind == WidgetKind::NUMBER ||
                            widget.kind == WidgetKind::STRIP;
    return kind_keeps && (widget.flags & WIDGET_FLAG_SHOW_PEAK) != 0;
}

// A record is drawn in VALUE and in NO_DATA. Nothing drawn from a signal shows while it is
// UNAVAILABLE or BLOCKED.
bool shows_records(WidgetState state) {
    return state == WidgetState::VALUE || state == WidgetState::NO_DATA;
}

}  // namespace

uint8_t resolve_channel(const SignalDictionary& dictionary, WidgetKind kind,
                        const Channel& channel) {
    // Invariant 8: by name, through the dictionary. A signal that did not exist when this
    // firmware was built resolves here exactly like one that did, because nothing here knows
    // what the build-time dictionary contained.
    const uint8_t slot = dictionary.slot_for_name(channel.signal_name);
    if (slot == SLOT_INVALID) {
        return SLOT_INVALID;
    }
    const SignalDescriptor* descriptor = dictionary.descriptor_for_slot(slot);
    if (descriptor == nullptr || descriptor->status != SignalStatus::ACTIVE) {
        return SLOT_INVALID;
    }

    // Gauge kind is part of meaning, not presentation. A boolean lamp may not consume an
    // arbitrary float, and a numeric gauge may not turn a boolean into a believable
    // measurement even if a malformed in-memory layout bypassed activation validation.
    if (descriptor->type != channel_signal_type(kind)) {
        return SLOT_INVALID;
    }

    // The gain and offset were written for source_unit (D-100). A dictionary that now carries
    // the signal in another unit would turn them into a confident wrong number, so the channel
    // is UNAVAILABLE and its gain is never applied.
    if (std::strcmp(channel.source_unit, descriptor->unit) != 0) {
        return SLOT_INVALID;
    }
    return slot;
}

float display_value(WidgetKind kind, const Channel& channel, float raw) {
    // A lamp converts nothing: its gain and offset are zero by rule (docs/14).
    if (kind == WidgetKind::LAMP) {
        return raw;
    }
    return channel.gain * raw + channel.offset;
}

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

const ChannelRender* RenderPlan::channel(uint8_t widget_index, uint8_t channel_index) const {
    if (widget_index >= widget_count || widget_index >= MAX_WIDGETS_PER_VIEW) {
        return nullptr;
    }
    const WidgetRender& widget = widgets[widget_index];
    if (channel_index >= widget.channel_count) {
        return nullptr;
    }
    const std::size_t index = static_cast<std::size_t>(widget.first_channel) + channel_index;
    if (index >= channel_count || index >= MAX_CHANNELS_PER_VIEW) {
        return nullptr;
    }
    return &channels[index];
}

LayoutValidationResult LayoutInterpreter::set_view(const View& view) {
    if (view.widget_count > MAX_WIDGETS_PER_VIEW || view.channel_count > MAX_CHANNELS_PER_VIEW ||
        view.reference_point_count > MAX_REFERENCE_POINTS_PER_VIEW) {
        LayoutValidationResult result;
        result.error = LayoutValidationError::WIDGET_LIMIT_EXCEEDED;
        return result;
    }
    has_layout_ = false;
    current_view_index_ = 0;
    view_ = view;
    reset_records();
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
    reset_records();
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
    // The records are every view's and carry on; only what was painted is forgotten.
    current_view_index_ = view_index;
    view_ = layout_.views[current_view_index_];
    invalidate();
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

uint8_t LayoutInterpreter::tracked_view_count() const {
    return has_layout_ ? layout_.view_count : 1;
}

const View& LayoutInterpreter::tracked_view(uint8_t view_index) const {
    if (!has_layout_ || view_index == current_view_index_) {
        return view_;
    }
    return layout_.views[view_index];
}

void LayoutInterpreter::reset_records() {
    // Power-on, or a new layout: no warning, no peak, no history.
    for (std::size_t view = 0; view < MAX_VIEWS_PER_LAYOUT; view++) {
        for (std::size_t channel = 0; channel < MAX_CHANNELS_PER_VIEW; channel++) {
            channel_records_[view][channel] = ChannelRecord();
        }
    }
    for (uint8_t view_index = 0; view_index < tracked_view_count(); view_index++) {
        const View& view = tracked_view(view_index);
        for (uint8_t widget_index = 0; widget_index < view.widget_count; widget_index++) {
            const Widget& widget = view.widgets[widget_index];
            WidgetHistory& history = histories_[view_index][widget_index];
            // Assigning the member makes it the union's active one.
            switch (widget.kind) {
                case WidgetKind::STRIP:
                    history.strip = StripHistory();
                    history.strip.reset(strip_window_ms(widget.param));
                    break;
                case WidgetKind::GFORCE:
                    history.gforce = GforceHistory();
                    history.gforce.reset(gforce_trail_length(widget.param));
                    break;
                case WidgetKind::XY:
                    history.xy = XyTrace();
                    history.xy.reset();
                    break;
                case WidgetKind::DIAL:
                case WidgetKind::NUMBER:
                case WidgetKind::BAR:
                case WidgetKind::LAMP:
                case WidgetKind::DUAL:
                case WidgetKind::COLUMNS:
                    break;
            }
        }
    }
}

void LayoutInterpreter::reset_peaks() {
    for (std::size_t view = 0; view < MAX_VIEWS_PER_LAYOUT; view++) {
        for (std::size_t channel = 0; channel < MAX_CHANNELS_PER_VIEW; channel++) {
            channel_records_[view][channel].peak.reset();
        }
    }
    for (uint8_t view_index = 0; view_index < tracked_view_count(); view_index++) {
        const View& view = tracked_view(view_index);
        for (uint8_t widget_index = 0; widget_index < view.widget_count; widget_index++) {
            if (view.widgets[widget_index].kind == WidgetKind::GFORCE) {
                histories_[view_index][widget_index].gforce.reset_envelope();
            }
        }
    }
}

uint32_t LayoutInterpreter::history_revision(uint8_t view_index, uint8_t widget_index) const {
    const WidgetHistory& history = histories_[view_index][widget_index];
    switch (tracked_view(view_index).widgets[widget_index].kind) {
        case WidgetKind::STRIP:
            return history.strip.revision();
        case WidgetKind::GFORCE:
            return history.gforce.revision();
        case WidgetKind::XY:
            return history.xy.revision();
        case WidgetKind::DIAL:
        case WidgetKind::NUMBER:
        case WidgetKind::BAR:
        case WidgetKind::LAMP:
        case WidgetKind::DUAL:
        case WidgetKind::COLUMNS:
            break;
    }
    return 0;
}

void LayoutInterpreter::resolve() {
    for (std::size_t view = 0; view < MAX_VIEWS_PER_LAYOUT; view++) {
        for (std::size_t channel = 0; channel < MAX_CHANNELS_PER_VIEW; channel++) {
            resolved_slot_[view][channel] = SLOT_INVALID;
        }
    }

    // Invariant 1. Without a dictionary bound to an authenticated identity there is nothing
    // to resolve against, and guessing is the failure this whole indirection exists to
    // prevent.
    if (incompatible_ || dictionary_ == nullptr || !dictionary_->is_renderable()) {
        return;
    }

    // Every channel of every view, so the records of a view not shown keep running.
    for (uint8_t view_index = 0; view_index < tracked_view_count(); view_index++) {
        const View& view = tracked_view(view_index);
        for (uint8_t widget_index = 0; widget_index < view.widget_count; widget_index++) {
            const Widget& widget = view.widgets[widget_index];
            const uint8_t first = view.first_channel(widget_index);
            for (uint8_t channel = 0; channel < widget.channel_count; channel++) {
                const std::size_t index = static_cast<std::size_t>(first) + channel;
                if (index >= view.channel_count || index >= MAX_CHANNELS_PER_VIEW) {
                    break;
                }
                resolved_slot_[view_index][index] =
                    resolve_channel(*dictionary_, widget.kind, view.channels[index]);
            }
        }
    }
}

std::size_t LayoutInterpreter::resolved_widget_count() const {
    std::size_t count = 0;
    for (uint8_t widget_index = 0; widget_index < view_.widget_count; widget_index++) {
        const uint8_t first = view_.first_channel(widget_index);
        const uint8_t channels = view_.widgets[widget_index].channel_count;
        bool resolved = channels > 0;
        for (uint8_t channel = 0; channel < channels && resolved; channel++) {
            const std::size_t index = static_cast<std::size_t>(first) + channel;
            resolved = index < view_.channel_count && index < MAX_CHANNELS_PER_VIEW &&
                       resolved_slot_[current_view_index_][index] != SLOT_INVALID;
        }
        if (resolved) {
            count++;
        }
    }
    return count;
}

void LayoutInterpreter::evaluate_widget(uint8_t view_index, uint8_t widget_index,
                                        const SignalSnapshot& snapshot, uint32_t now_ms,
                                        bool renderable, bool shift_moved,
                                        RenderPlan* plan_out) {
    const View& view = tracked_view(view_index);
    const Widget& widget = view.widgets[widget_index];

    // The widget's share of the view's channels, cut at the end of the list: a validated
    // layout's counts add up, a legacy set_view() view's need not.
    const uint8_t first = view.first_channel(widget_index);
    uint8_t count = widget.channel_count;
    if (count > MAX_CHANNELS_PER_WIDGET) {
        count = MAX_CHANNELS_PER_WIDGET;
    }
    if (first >= view.channel_count) {
        count = 0;
    } else if (static_cast<std::size_t>(first) + count > view.channel_count) {
        count = static_cast<uint8_t>(view.channel_count - first);
    }

    const SignalDictionary* dictionary = renderable ? dictionary_ : nullptr;
    Reading readings[MAX_CHANNELS_PER_WIDGET];
    WidgetState state = WidgetState::VALUE;
    uint16_t age_ms = 0;
    if (count == 0) {
        state = renderable ? WidgetState::UNAVAILABLE : WidgetState::BLOCKED;
        age_ms = AGE_MS_STALE_UNKNOWN;
    }
    for (uint8_t channel = 0; channel < count; channel++) {
        const std::size_t index = static_cast<std::size_t>(first) + channel;
        readings[channel] = read_channel(dictionary, resolved_slot_[view_index][index], widget.kind,
                                         view.channels[index], snapshot, now_ms);
        state = more_severe(state, readings[channel].state);
        if (readings[channel].age_ms > age_ms) {
            age_ms = readings[channel].age_ms;
        }
    }
    if (reads_as_one(widget.kind) && state != WidgetState::VALUE) {
        for (uint8_t channel = 0; channel < count; channel++) {
            readings[channel].state = state;
            readings[channel].value = NAN;
        }
    }

    // The records, for every view whether shown or not.
    for (uint8_t channel = 0; channel < count; channel++) {
        const std::size_t index = static_cast<std::size_t>(first) + channel;
        ChannelRecord& record = channel_records_[view_index][index];
        const Reading& reading = readings[channel];
        if (reading.state == WidgetState::VALUE && has_thresholds(widget.kind)) {
            // columns judges every column by channel 0's thresholds (docs/14).
            const Channel& thresholds =
                widget.kind == WidgetKind::COLUMNS ? view.channels[first] : view.channels[index];
            record.warning.update(thresholds, reading.value, now_ms);
        } else {
            // Warning is a kind of VALUE. A channel with no value is not in it, and enters it
            // afresh, blinking, when a value past the threshold returns.
            record.warning.clear();
        }
        if (reading.state == WidgetState::VALUE && keeps_peak(widget)) {
            record.peak.offer(reading.value);
        }
    }
    WidgetHistory& history = histories_[view_index][widget_index];
    switch (widget.kind) {
        case WidgetKind::STRIP:
            history.strip.advance(now_ms, count > 0 && readings[0].state == WidgetState::VALUE,
                                  readings[0].value);
            break;
        case WidgetKind::GFORCE:
            if (state == WidgetState::VALUE && count >= 2) {
                history.gforce.offer(readings[0].value, readings[1].value,
                                     view.channels[first].dirty_epsilon,
                                     view.channels[first + 1u].dirty_epsilon);
            } else {
                history.gforce.drop_trail();
            }
            break;
        case WidgetKind::XY:
            history.xy.expire(now_ms);
            if (state == WidgetState::VALUE && count >= 2) {
                history.xy.offer(view.channels[first], readings[0].value, readings[1].value,
                                 view.channels[first + 1u].dirty_epsilon, now_ms);
            } else {
                history.xy.clear();
            }
            break;
        case WidgetKind::DIAL:
        case WidgetKind::NUMBER:
        case WidgetKind::BAR:
        case WidgetKind::LAMP:
        case WidgetKind::DUAL:
        case WidgetKind::COLUMNS:
            break;
    }

    if (plan_out == nullptr) {
        return;
    }

    // The current view's plan.
    WidgetRender& render = plan_out->widgets[widget_index];
    const Channel& channel_0 = count > 0 ? view.channels[first] : NO_CHANNEL;
    render.kind = widget.kind;
    render.state = state;
    render.age_ms = age_ms;
    render.first_channel = first;
    render.channel_count = count;
    render.label = channel_0.label;
    render.decimals = channel_0.decimals;
    render.value = state == WidgetState::VALUE && count > 0 ? readings[0].value : NAN;
    // The unit's text only once the dictionary confirmed the unit the conversion was written
    // for: a channel that is VALUE or NO_DATA resolved, one that is not did not.
    render.unit = count > 0 && shows_records(readings[0].state) ? display_unit_text(channel_0.unit)
                                                                 : "";
    const GaugeStyle* style = style_for_widget(widget_index);
    render.colors = style == nullptr ? GaugeColors() : style->colors;

    if (shows_records(state)) {
        switch (widget.kind) {
            case WidgetKind::STRIP:
                render.strip = &history.strip;
                break;
            case WidgetKind::GFORCE:
                render.gforce = &history.gforce;
                break;
            case WidgetKind::XY:
                render.xy = &history.xy;
                break;
            case WidgetKind::DIAL:
            case WidgetKind::NUMBER:
            case WidgetKind::BAR:
            case WidgetKind::LAMP:
            case WidgetKind::DUAL:
            case WidgetKind::COLUMNS:
                break;
        }
    }
    if (widget.kind == WidgetKind::XY && widget.reference_point_count > 0) {
        const uint8_t first_point = view.first_reference_point(widget_index);
        if (first_point < view.reference_point_count) {
            const uint8_t available = static_cast<uint8_t>(view.reference_point_count - first_point);
            render.reference_points = &view.reference_points[first_point];
            render.reference_point_count = widget.reference_point_count < available
                                               ? widget.reference_point_count
                                               : available;
        }
    }

    bool any_channel_dirty = false;
    for (uint8_t channel = 0; channel < count; channel++) {
        const std::size_t index = static_cast<std::size_t>(first) + channel;
        const Channel& source = view.channels[index];
        const Reading& reading = readings[channel];
        const ChannelRecord& record = channel_records_[view_index][index];
        ChannelRender& out = plan_out->channels[index];
        out.state = reading.state;
        out.value = reading.state == WidgetState::VALUE ? reading.value : NAN;
        out.age_ms = reading.age_ms;
        out.label = source.label;
        out.decimals = source.decimals;
        out.unit = shows_records(reading.state) ? display_unit_text(source.unit) : "";
        if (reading.state == WidgetState::VALUE) {
            // A lamp has no scale: off and on are not ends of one.
            out.beyond = widget.kind == WidgetKind::LAMP ? ScaleEnd::INSIDE
                                                         : scale_end(source, reading.value);
            out.warning = record.warning.active();
            out.warning_since_ms = out.warning ? record.warning.since_ms() : 0;
        } else {
            out.beyond = ScaleEnd::INSIDE;
            out.warning = false;
            out.warning_since_ms = 0;
        }
        out.peak = keeps_peak(widget) && record.peak.held() && shows_records(reading.state)
                       ? record.peak.value()
                       : NAN;

        // D-067's rule, per channel: measured against what was last marked for repaint, in
        // the display unit, so many sub-epsilon steps cannot drift from what is on screen.
        PaintedChannel& painted = painted_channel_[index];
        out.dirty = !have_previous_ || painted.state != out.state ||
                    values_differ(painted.value, out.value, source.dirty_epsilon) ||
                    painted.beyond != out.beyond || painted.warning != out.warning ||
                    values_differ(painted.peak, out.peak, source.dirty_epsilon);
        if (out.dirty) {
            painted.state = out.state;
            painted.value = out.value;
            painted.beyond = out.beyond;
            painted.warning = out.warning;
            painted.peak = out.peak;
            any_channel_dirty = true;
        }
    }

    const uint32_t revision = history_revision(view_index, widget_index);
    render.dirty = shift_moved || !have_previous_ || painted_state_[widget_index] != state ||
                   any_channel_dirty || painted_revision_[widget_index] != revision;
    if (render.dirty) {
        painted_state_[widget_index] = state;
        painted_revision_[widget_index] = revision;
    }
}

void LayoutInterpreter::evaluate(const SignalSnapshot& snapshot, uint32_t now_ms,
                                 RenderPlan& plan_out) {
    plan_out = RenderPlan();
    plan_out.widget_count = view_.widget_count;
    plan_out.channel_count = view_.channel_count;
    plan_out.shift_x = shift_x_;
    plan_out.shift_y = shift_y_;
    plan_out.now_ms = now_ms;

    const bool shift_moved =
        !have_previous_ || previous_shift_x_ != shift_x_ || previous_shift_y_ != shift_y_;

    const bool renderable = !incompatible_ && dictionary_ != nullptr && dictionary_->is_renderable();

    for (uint8_t view_index = 0; view_index < tracked_view_count(); view_index++) {
        const View& view = tracked_view(view_index);
        const bool current = !has_layout_ || view_index == current_view_index_;
        for (uint8_t widget_index = 0; widget_index < view.widget_count; widget_index++) {
            evaluate_widget(view_index, widget_index, snapshot, now_ms, renderable, shift_moved,
                            current ? &plan_out : nullptr);
        }
    }

    // Anything that is not a live value makes the screen degraded, whether it is an
    // unresolved name or a stale group, on any channel. docs/09-versioning.md asks for a
    // persistent badge when part of a view is not working, and "part of it is blank because
    // the PID stopped answering" is exactly that from the driver's seat.
    bool any_not_value = false;
    for (std::size_t index = 0; index < plan_out.widget_count; index++) {
        if (plan_out.widgets[index].state != WidgetState::VALUE) {
            any_not_value = true;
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
