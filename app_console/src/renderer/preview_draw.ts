// The preview's drawing: one function per widget draw, and one for the overlays.
//
// This is the seam GV8's second half fills. Each drawer takes the element to draw into, the
// widget, its state as `designer/preview_state.ts` resolved it (every channel's state, display
// value, warning, over-range and text) and its style record, and draws nothing else. Today the
// drawers are placeholders, the shapes the editor drew before the designer: a number for most
// kinds, a ring and needle for a dial, a track for a bar, a disc for a lamp, and an xy reference
// run as a dashed line. The styled drawers replace `PLACEHOLDER_DRAWERS` one kind at a time, from
// GV5's generated tables, without touching the editor: the state, the style and the widget are
// all they are given.

import { DISPLAY_UNIT_TEXT, type GaugeKind } from "../display_studio/domain/gauge_enums";
import { widget_label, type GaugeChannel, type GaugeInstance, type GaugeStyle } from "../display_studio/domain/model";
import type { ViewPreview, WidgetPreview } from "../display_studio/designer/preview_state";

/** Draws one widget into `target`, an element already placed at the widget's bounds. */
export type WidgetDrawer = (target: HTMLElement, widget: GaugeInstance, state: WidgetPreview, style: GaugeStyle | undefined) => void;

const rgb_hex = (value: number): string => `#${value.toString(16).padStart(6, "0")}`;

const append_text = (parent: HTMLElement, tag_name: "span" | "strong", class_name: string, text: string): HTMLElement => {
    const element = document.createElement(tag_name);
    element.className = class_name;
    element.textContent = text;
    parent.appendChild(element);
    return element;
};

const unit_text = (channel: GaugeChannel | undefined): string =>
    channel?.unit === null || channel?.unit === undefined ? "" : DISPLAY_UNIT_TEXT[channel.unit];

/** Where the first channel's value sits on its scale, 0 to 1, held at the ends. */
const ratio_of = (widget: GaugeInstance, state: WidgetPreview): number => {
    const channel = widget.channels[0];
    const value = state.channels[0]?.value ?? null;
    if (channel === undefined || value === null) {
        return 0;
    }
    const span = channel.scale.maximum - channel.scale.minimum;
    return span > 0 ? Math.max(0, Math.min(1, (value - channel.scale.minimum) / span)) : 0;
};

/** The first channel's text, as the placeholders show one number. */
const text_of = (state: WidgetPreview): string => state.channels[0]?.text ?? "";

const draw_number_placeholder: WidgetDrawer = (target, widget, state) => {
    target.classList.add("gauge-number");
    append_text(target, "strong", "gauge-value", text_of(state));
    append_text(target, "span", "gauge-unit", unit_text(widget.channels[0]));
};

const draw_dial_placeholder: WidgetDrawer = (target, widget, state) => {
    target.classList.add("gauge-dial");
    const face = document.createElement("span");
    face.className = "dial-face";
    face.style.setProperty("--needle-angle", `${String(-120 + ratio_of(widget, state) * 240)}deg`);
    append_text(face, "strong", "dial-value", text_of(state));
    target.appendChild(face);
    append_text(target, "span", "gauge-unit", unit_text(widget.channels[0]));
};

const draw_bar_placeholder: WidgetDrawer = (target, widget, state) => {
    target.classList.add("gauge-bar");
    const readout = document.createElement("span");
    readout.className = "bar-readout";
    append_text(readout, "strong", "", text_of(state));
    append_text(readout, "span", "gauge-unit", unit_text(widget.channels[0]));
    target.appendChild(readout);
    const track = document.createElement("span");
    track.className = "bar-track";
    const fill = document.createElement("span");
    fill.className = "bar-fill";
    fill.style.setProperty("--fill", `${String(ratio_of(widget, state) * 100)}%`);
    track.appendChild(fill);
    target.appendChild(track);
};

const draw_lamp_placeholder: WidgetDrawer = (target, _widget, state) => {
    target.classList.add("gauge-lamp");
    if (state.channels[0]?.value === 1) {
        target.classList.add("is-on");
    }
    const light = document.createElement("span");
    light.className = "lamp-light";
    target.appendChild(light);
    append_text(target, "strong", "gauge-state-note", text_of(state));
};

const SVG = "http://www.w3.org/2000/svg";

/** A number, and the reference run as a dashed line over the plot area, when there is one. */
const draw_xy_placeholder: WidgetDrawer = (target, widget, state, style) => {
    draw_number_placeholder(target, widget, state, style);
    const [x_channel, y_channel] = widget.channels;
    if (widget.reference_run.length < 2 || x_channel === undefined || y_channel === undefined) {
        return;
    }
    const x_span = x_channel.scale.maximum - x_channel.scale.minimum;
    const y_span = y_channel.scale.maximum - y_channel.scale.minimum;
    const svg = document.createElementNS(SVG, "svg");
    svg.setAttribute("class", "reference-run");
    svg.setAttribute("viewBox", "0 0 100 100");
    svg.setAttribute("preserveAspectRatio", "none");
    const line = document.createElementNS(SVG, "polyline");
    // The plot area of xy's geometry, as ratios of the bounds: 0.16 to 0.86 across, 0.40 to 0.735 down.
    line.setAttribute("points", widget.reference_run.map((point) => {
        const x = 16 + 70 * ((point.x - x_channel.scale.minimum) / (x_span || 1));
        const y = 73.5 - 33.5 * ((point.y - y_channel.scale.minimum) / (y_span || 1));
        return `${x.toFixed(2)},${y.toFixed(2)}`;
    }).join(" "));
    svg.appendChild(line);
    target.appendChild(svg);
};

/** The drawers by kind. The kinds the editor drew no shape for before are drawn as a number. */
export const PLACEHOLDER_DRAWERS: Readonly<Record<GaugeKind, WidgetDrawer>> = {
    dial: draw_dial_placeholder,
    number: draw_number_placeholder,
    bar: draw_bar_placeholder,
    lamp: draw_lamp_placeholder,
    dual: draw_number_placeholder,
    columns: draw_number_placeholder,
    gforce: draw_number_placeholder,
    strip: draw_number_placeholder,
    xy: draw_xy_placeholder
};

const STATE_WORDS: Readonly<Record<WidgetPreview["state"], string | null>> = {
    value: null,
    no_data: "No data",
    unavailable: "Unavailable",
    blocked: "Blocked"
};

/**
 * Draws a widget: its style's colours as the element's custom properties, its state as classes and
 * a small badge, then the kind's drawer. The drawer table is the one to replace.
 */
export const draw_widget = (
    target: HTMLElement,
    widget: GaugeInstance,
    state: WidgetPreview,
    style: GaugeStyle | undefined,
    drawers: Readonly<Record<GaugeKind, WidgetDrawer>> = PLACEHOLDER_DRAWERS
): void => {
    if (style !== undefined) {
        target.style.setProperty("--gauge-background", rgb_hex(style.colors.background_rgb));
        target.style.setProperty("--gauge-foreground", rgb_hex(style.colors.foreground_rgb));
        target.style.setProperty("--gauge-accent", rgb_hex(style.colors.accent_rgb));
        target.style.setProperty("--gauge-muted", rgb_hex(style.colors.muted_rgb));
        target.style.setProperty("--gauge-warning", rgb_hex(style.colors.warning_rgb));
        target.style.setProperty("--gauge-track", rgb_hex(style.colors.track_rgb));
        target.style.setProperty("--gauge-accent2", rgb_hex(style.colors.accent2_rgb));
    }
    append_text(target, "span", "widget-selection-label", widget_label(widget));
    drawers[widget.kind](target, widget, state, style);
    const over_range = state.channels.some((channel) => channel.over_range !== null);
    target.classList.toggle("is-warning", state.warning);
    target.classList.toggle("is-missing", state.state === "no_data");
    target.classList.toggle("is-unavailable", state.state === "unavailable");
    target.classList.toggle("is-blocked", state.state === "blocked");
    const words = STATE_WORDS[state.state] ?? (over_range ? "Over range" : state.warning ? "Warning" : null);
    if (words !== null) {
        append_text(target, "span", "state-badge", words);
    }
};

/** The overlays, drawn last: the degraded badge on any layout, the notice on the built-in one. */
/** Where the overlays sit, from design_rules.json's reserved zones. */
export interface OverlayZones {
    badge: { cx: number; cy: number; r: number };
    notice: readonly [number, number, number, number];
}

export const draw_overlays = (
    layer: HTMLElement,
    preview: ViewPreview,
    style: GaugeStyle | undefined,
    panel: { width_px: number; height_px: number },
    zones: OverlayZones
): void => {
    const percent = (value: number, of: number): string => `${String((value / of) * 100)}%`;
    if (preview.built_in_notice) {
        const notice = document.createElement("span");
        notice.className = "overlay-notice";
        notice.textContent = "BUILT-IN";
        const [x, y, width, height] = zones.notice;
        notice.style.left = percent(x, panel.width_px);
        notice.style.top = percent(y, panel.height_px);
        notice.style.width = percent(width, panel.width_px);
        notice.style.height = percent(height, panel.height_px);
        if (style !== undefined) {
            notice.style.color = rgb_hex(style.colors.muted_rgb);
        }
        layer.appendChild(notice);
    }
    if (preview.degraded_badge) {
        const badge = document.createElement("span");
        badge.className = "overlay-badge";
        badge.textContent = "!";
        const { cx, cy, r } = zones.badge;
        badge.style.left = percent(cx - r, panel.width_px);
        badge.style.top = percent(cy - r, panel.height_px);
        badge.style.width = percent(2 * r, panel.width_px);
        badge.style.height = percent(2 * r, panel.height_px);
        if (style !== undefined) {
            badge.style.background = rgb_hex(style.colors.warning_rgb);
            badge.style.color = rgb_hex(style.colors.background_rgb);
        }
        layer.appendChild(badge);
    }
};
