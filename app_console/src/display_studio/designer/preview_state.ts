// The preview's states: what each widget shows, as data a preview renderer draws from
// (EDITOR_NOTES, "Preview states").
//
// The state control is the strip of the six states below the screens (`STRIP_STATES`). It applies
// to the selected widgets, or to the whole view when nothing is selected: the Value tile's slider
// runs from below the scale's minimum to above its maximum (normal, warning and over-range); the
// other tiles show a warning, over-range, `no_data`, `unavailable` or `blocked`; and two toggles
// set the degraded badge and the built-in-layout notice. The strip and the Install dialog draw the
// view in every state side by side.
//
// Nothing here draws. `view_preview()` resolves every channel of every widget to a state, a value
// in its display unit, whether it is past a threshold or a scale end, and the text the Gauge
// would show; the renderer draws each widget from that, its style and its kind.

import type { DisplayView, GaugeChannel, GaugeInstance } from "../domain/model";
import { takes_thresholds } from "./flow";

export type PreviewMode = "value" | "no_data" | "unavailable" | "blocked";

/** Where a value comes from: the slider, or a value chosen per channel to show a state. */
export type PreviewValue =
    | { kind: "position"; position: number }
    | { kind: "warning" }
    | { kind: "over_range" };

/** The slider runs over this much of the scale: from 10 % below its minimum to 10 % above its
 * maximum, so it reaches over-range at both ends. */
export const SLIDER_RANGE = { minimum: -0.1, maximum: 1.1 } as const;

export interface PreviewControl {
    mode: PreviewMode;
    value: PreviewValue;
    degraded_badge: boolean;
    built_in_notice: boolean;
}

export const DEFAULT_PREVIEW_CONTROL: PreviewControl = {
    mode: "value",
    value: { kind: "position", position: 0.5 },
    degraded_badge: false,
    built_in_notice: false
};

/** One channel as the preview shows it. */
export interface ChannelPreview {
    state: PreviewMode;
    /** In the display unit; null unless the state is `value`. A lamp's is 1 when lit, 0 when not. */
    value: number | null;
    /** Past `warn_lo` or `warn_hi` (of channel 0 on columns, of the y channel on xy). */
    warning: boolean;
    /** Past a scale end: the indicator stops there and the value text shows the true number. */
    over_range: "minimum" | "maximum" | null;
    /** The value text: the number at the scale's decimals, `---` for no data, nothing otherwise. */
    text: string;
}

export interface WidgetPreview {
    widget_id: string;
    /** The widget's own state: its most severe channel's. The control sets every channel of a
     * widget alike, so per-channel states (one column unavailable) are the renderer's to add. */
    state: PreviewMode;
    warning: boolean;
    channels: ChannelPreview[];
    /** Whether the state control set it (it is selected, or nothing is). */
    controlled: boolean;
}

export interface ViewPreview {
    widgets: WidgetPreview[];
    degraded_badge: boolean;
    built_in_notice: boolean;
}

const SEVERITY: Readonly<Record<PreviewMode, number>> = { value: 0, no_data: 1, unavailable: 2, blocked: 3 };

const span_of = (channel: GaugeChannel): number => channel.scale.maximum - channel.scale.minimum;

/** A value past the warning threshold the channel has; null when it has none. */
const warning_value = (channel: GaugeChannel): number | null => {
    const span = span_of(channel);
    if (channel.warn_hi !== null) {
        const value = channel.warn_hi + (channel.scale.maximum - channel.warn_hi) / 2;
        return value > channel.warn_hi ? value : channel.warn_hi + span * 0.01;
    }
    if (channel.warn_lo !== null) {
        const value = channel.scale.minimum + (channel.warn_lo - channel.scale.minimum) / 2;
        return value < channel.warn_lo ? value : channel.warn_lo - span * 0.01;
    }
    return null;
};

/** The value a channel shows for `value`, before its state is judged. */
export const preview_value_of = (widget: GaugeInstance, channel_index: number, value: PreviewValue): number => {
    const channel = widget.channels[channel_index]!;
    const span = span_of(channel);
    if (value.kind === "position") {
        return channel.scale.minimum + value.position * span;
    }
    if (value.kind === "over_range") {
        return channel.scale.maximum + span * 0.05;
    }
    // Warning: the channel whose thresholds count is pushed past them; the others sit mid-scale.
    const judge = threshold_channel_index(widget, channel_index);
    const judged = widget.channels[judge];
    const past = judged === undefined ? null : warning_value(judged);
    if (widget.kind === "columns") {
        return past ?? channel.scale.minimum + span * 0.94;
    }
    if (judge !== channel_index) {
        return channel.scale.minimum + span / 2;
    }
    return past ?? channel.scale.minimum + span * 0.94;
};

/** The channel whose thresholds judge `channel_index`: channel 0 on columns, y on xy. */
const threshold_channel_index = (widget: GaugeInstance, channel_index: number): number =>
    widget.kind === "columns" ? 0 : widget.kind === "xy" ? 1 : channel_index;

/** The value text a Gauge shows: the scale's decimals, `---` for no data, nothing otherwise. */
export const format_preview_value = (channel: GaugeChannel, state: PreviewMode, value: number | null, kind: GaugeInstance["kind"]): string => {
    if (state === "no_data") {
        return "---";
    }
    if (state !== "value" || value === null) {
        return "";
    }
    if (kind === "lamp") {
        return value >= 0.5 ? "ON" : "OFF";
    }
    return value.toFixed(Math.max(0, Math.min(3, channel.scale.decimals)));
};

/** One channel in `mode` with `value`. */
export const channel_preview = (widget: GaugeInstance, channel_index: number, mode: PreviewMode, value: number): ChannelPreview => {
    const channel = widget.channels[channel_index]!;
    if (mode !== "value") {
        return { state: mode, value: null, warning: false, over_range: null, text: format_preview_value(channel, mode, null, widget.kind) };
    }
    if (widget.kind === "lamp") {
        const lit = value >= 0.5 ? 1 : 0;
        return { state: "value", value: lit, warning: false, over_range: null, text: format_preview_value(channel, "value", lit, "lamp") };
    }
    const judge_index = threshold_channel_index(widget, channel_index);
    const judge = widget.channels[judge_index];
    const judged_value = judge_index === channel_index ? value : null;
    const warning = judge !== undefined && takes_thresholds(widget.kind, judge_index) && judged_value !== null &&
        ((judge.warn_hi !== null && judged_value > judge.warn_hi) || (judge.warn_lo !== null && judged_value < judge.warn_lo));
    const over_range = value > channel.scale.maximum ? "maximum" : value < channel.scale.minimum ? "minimum" : null;
    return { state: "value", value, warning, over_range, text: format_preview_value(channel, "value", value, widget.kind) };
};

/** A widget's channels in one mode and value, and the state that makes of the widget. */
export const widget_preview = (
    widget: GaugeInstance,
    mode: PreviewMode,
    value_of: (channel_index: number) => number,
    controlled: boolean
): WidgetPreview => {
    let channels = widget.channels.map((_, index) => channel_preview(widget, index, mode, value_of(index)));
    if (widget.kind === "columns") {
        // Every column is judged by channel 0's thresholds.
        const zero = widget.channels[0];
        channels = channels.map((channel) => ({
            ...channel,
            warning: channel.state === "value" && zero !== undefined && channel.value !== null &&
                ((zero.warn_hi !== null && channel.value > zero.warn_hi) || (zero.warn_lo !== null && channel.value < zero.warn_lo))
        }));
    }
    const worst = channels.reduce<PreviewMode>((state, channel) => SEVERITY[channel.state] > SEVERITY[state] ? channel.state : state, "value");
    const warning = widget.kind === "xy" ? channels[1]?.warning === true : channels.some((channel) => channel.warning);
    return { widget_id: widget.id, state: worst, warning: worst === "value" && warning, channels, controlled };
};

/**
 * Every widget of the view as the preview shows it. The control applies to the selected widgets,
 * or to all when none is selected; the others show `baseline`, a value per channel in its display
 * unit (the preview's sample reading).
 */
export const view_preview = (
    view: DisplayView,
    control: PreviewControl,
    selected_ids: readonly string[],
    baseline: (widget: GaugeInstance, channel_index: number) => number
): ViewPreview => {
    const targets = new Set(selected_ids.length === 0 ? view.widgets.map((widget) => widget.id) : selected_ids);
    return {
        widgets: view.widgets.map((widget) => targets.has(widget.id)
            ? widget_preview(widget, control.mode, (index) => preview_value_of(widget, index, control.value), true)
            : widget_preview(widget, "value", (index) => baseline(widget, index), false)),
        degraded_badge: control.degraded_badge,
        built_in_notice: control.built_in_notice
    };
};

/** The strip, and the Install dialog: the view in each state, side by side. */
export interface StripState {
    id: "value_mid" | "warning" | "over_range" | "no_data" | "unavailable" | "blocked";
    label: string;
    control: PreviewControl;
}

const strip_control = (mode: PreviewMode, value: PreviewValue): PreviewControl => ({ ...DEFAULT_PREVIEW_CONTROL, mode, value });

export const STRIP_STATES: readonly StripState[] = [
    { id: "value_mid", label: "Value, mid scale", control: strip_control("value", { kind: "position", position: 0.5 }) },
    { id: "warning", label: "Warning", control: strip_control("value", { kind: "warning" }) },
    { id: "over_range", label: "Over range", control: strip_control("value", { kind: "over_range" }) },
    { id: "no_data", label: "No data", control: strip_control("no_data", { kind: "position", position: 0.5 }) },
    { id: "unavailable", label: "Unavailable", control: strip_control("unavailable", { kind: "position", position: 0.5 }) },
    { id: "blocked", label: "Blocked", control: strip_control("blocked", { kind: "position", position: 0.5 }) }
];

/** The strip's frames for a view: every widget in each state. The value frame sits at `position`
 * on the scale (the slider's), mid scale by default. */
export const strip_frames = (view: DisplayView, position = 0.5): { state: StripState; preview: ViewPreview }[] =>
    STRIP_STATES.map((state) => {
        const control = state.id === "value_mid" ? { ...state.control, value: { kind: "position" as const, position } } : state.control;
        return { state, preview: view_preview(view, control, [], () => 0) };
    });

/** The strip state a control shows: the tile it highlights. A slider value past a threshold or a
 * scale end is still the Value tile's: only the Warning and Over range tiles choose their value. */
export const strip_state_of = (control: PreviewControl): StripState["id"] => {
    if (control.mode !== "value") {
        return control.mode;
    }
    return control.value.kind === "position" ? "value_mid" : control.value.kind;
};

/** The control after a click on a strip tile: that tile's state, keeping the two toggles and the
 * slider's position (which the Value tile returns to). */
export const select_strip_state = (control: PreviewControl, id: StripState["id"]): PreviewControl => {
    const state = STRIP_STATES.find((candidate) => candidate.id === id)!;
    const slider = control.value.kind === "position" ? control.value : DEFAULT_PREVIEW_CONTROL.value;
    const chooses_value = state.control.mode === "value" && state.control.value.kind !== "position";
    return { ...control, mode: state.control.mode, value: chooses_value ? state.control.value : slider };
};

/** The slider moved: the Value tile, at `position`. */
export const slide_to = (control: PreviewControl, position: number): PreviewControl =>
    ({ ...control, mode: "value", value: { kind: "position", position } });
