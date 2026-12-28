// The preview's drawing: one drawer per widget kind, the overlays, and whole faces for the state
// strip and the toolbox's thumbnails.
//
// Each drawer takes the element to draw into (already placed at the widget's bounds), the widget,
// its state as `designer/preview_state.ts` resolved it, and its style record. It builds the
// widget's scene (`display_studio/preview/scene.ts`), paints it with the style's tables
// (`painter.ts`, GV5's generated tables, never the golden PNGs) and puts the SVG into an `<svg>`
// whose viewBox is the widget's bounds in panel pixels, so the drawing scales with the panel and
// a drag moves it without a redraw. Parts drawn past the bounds (the over-range chevron, the
// glow, the edge band) show; the panel's own edge clips them, as the Gauge's does.

import { DISPLAY_UNIT_TEXT, type GaugeKind } from "../display_studio/domain/gauge_enums";
import { widget_label, type GaugeInstance, type GaugeStyle } from "../display_studio/domain/model";
import type { ViewPreview, WidgetPreview } from "../display_studio/designer/preview_state";
import { palette_of_tables } from "../display_studio/preview/geometry";
import { paint, paint_overlays } from "../display_studio/preview/painter";
import { palette_of_record, scene_of, tables_for_record } from "../display_studio/preview/scene";
import { prims_markup } from "../display_studio/preview/svg";

/** Draws one widget into `target`, an element already placed at the widget's bounds. */
export type WidgetDrawer = (target: HTMLElement, widget: GaugeInstance, state: WidgetPreview, style: GaugeStyle | undefined) => void;

const SVG_NS = "http://www.w3.org/2000/svg";

/** A widget's SVG markup, in panel pixels. */
export const widget_markup = (widget: GaugeInstance, state: WidgetPreview, style: GaugeStyle | undefined): string => {
    const scene = scene_of(widget, state, style);
    return prims_markup(paint(scene), scene.palette.font_id);
};

const svg_element = (view_box: string, class_name: string, markup: string): SVGSVGElement => {
    const svg = document.createElementNS(SVG_NS, "svg");
    svg.setAttribute("viewBox", view_box);
    svg.setAttribute("class", class_name);
    svg.setAttribute("aria-hidden", "true");
    svg.setAttribute("overflow", "visible");
    // The markup is the painter's own, its text escaped (svg.ts).
    svg.innerHTML = markup;
    return svg;
};

/** Every kind draws with the styled painter; the table keeps the seam of one drawer per kind. */
const draw_styled: WidgetDrawer = (target, widget, state, style) => {
    const { x, y, width, height } = widget.bounds;
    target.appendChild(svg_element(`${String(x)} ${String(y)} ${String(width)} ${String(height)}`, "gauge-drawing", widget_markup(widget, state, style)));
};

export const STYLED_DRAWERS: Readonly<Record<GaugeKind, WidgetDrawer>> = {
    dial: draw_styled,
    number: draw_styled,
    bar: draw_styled,
    lamp: draw_styled,
    dual: draw_styled,
    columns: draw_styled,
    gforce: draw_styled,
    strip: draw_styled,
    xy: draw_styled
};

/** What a screen reader hears of a widget's state; the drawing shows it. */
const state_words = (state: WidgetPreview): string => {
    if (state.state === "no_data") {
        return "no data";
    }
    if (state.state !== "value") {
        return state.state;
    }
    const over = state.channels.some((channel) => channel.over_range !== null);
    const text = state.channels.map((channel) => channel.text).filter((value) => value !== "").join(", ");
    return `${text}${over ? ", over range" : state.warning ? ", warning" : ""}`;
};

/**
 * Draws a widget: its kind's drawer, a name tag shown when it is selected or hovered, and its state
 * as classes and words for assistive technology.
 */
export const draw_widget = (
    target: HTMLElement,
    widget: GaugeInstance,
    state: WidgetPreview,
    style: GaugeStyle | undefined,
    drawers: Readonly<Record<GaugeKind, WidgetDrawer>> = STYLED_DRAWERS
): void => {
    drawers[widget.kind](target, widget, state, style);
    const tag = document.createElement("span");
    tag.className = "widget-selection-label";
    const unit = widget.channels[0]?.unit;
    tag.textContent = `${widget_label(widget) || widget.kind}${unit === null || unit === undefined || DISPLAY_UNIT_TEXT[unit] === "" ? "" : ` · ${DISPLAY_UNIT_TEXT[unit]}`}`;
    target.appendChild(tag);
    target.dataset.previewState = state_words(state);
    target.classList.toggle("is-warning", state.warning);
    target.classList.toggle("is-missing", state.state === "no_data");
    target.classList.toggle("is-unavailable", state.state === "unavailable");
    target.classList.toggle("is-blocked", state.state === "blocked");
};

/** The face's colour: the first widget's palette background, or black for an empty view. */
export const face_color = (widgets: readonly GaugeInstance[], style_of: (widget: GaugeInstance) => GaugeStyle | undefined): string => {
    const first = widgets[0];
    const style = first === undefined ? undefined : style_of(first);
    if (style === undefined) {
        return "#000000";
    }
    return palette_of_record(tables_for_record(style), style).roles.background;
};

/** The overlays' markup, in panel pixels: the degraded badge on any layout, the notice on the
 * built-in one, where the style's tables put them (design_rules.json reserves the same zones) and
 * in `style`'s palette. */
export const overlays_markup = (preview: ViewPreview, style: GaugeStyle | undefined): string => {
    if (!preview.degraded_badge && !preview.built_in_notice) {
        return "";
    }
    const tables = tables_for_record(style);
    const palette = style === undefined ? palette_of_tables(tables, tables.palettes[0]!) : palette_of_record(tables, style);
    return prims_markup(paint_overlays(tables, palette, { badge: preview.degraded_badge, notice: preview.built_in_notice }), palette.font_id);
};

/** The overlays, drawn last over the canvas's widgets. */
export const draw_overlays = (
    layer: HTMLElement,
    preview: ViewPreview,
    style: GaugeStyle | undefined,
    panel: { width_px: number; height_px: number }
): void => {
    const markup = overlays_markup(preview, style);
    if (markup !== "") {
        layer.appendChild(svg_element(`0 0 ${String(panel.width_px)} ${String(panel.height_px)}`, "overlay-layer", markup));
    }
};

/** The part of the panel a face drawing shows, and whether its background is the round face or
 * a rounded square of the frame. */
export interface FaceFrame {
    x: number;
    y: number;
    width: number;
    height: number;
    round: boolean;
}

/** A whole face as one SVG: its background, each widget in its state, and the overlays. For the
 * state strip and the toolbox's thumbnails, which are not edited. */
export const face_svg = (
    widgets: readonly GaugeInstance[],
    preview: ViewPreview,
    style_of: (widget: GaugeInstance) => GaugeStyle | undefined,
    panel: { width_px: number; height_px: number },
    class_name: string,
    frame: FaceFrame = { x: 0, y: 0, width: panel.width_px, height: panel.height_px, round: true }
): SVGSVGElement => {
    const { x, y, width: w, height: h } = frame;
    const fill = face_color(widgets, style_of);
    const background = frame.round
        ? `<circle cx="${String(x + w / 2)}" cy="${String(y + h / 2)}" r="${String(Math.min(w, h) / 2)}" fill="${fill}"/>`
        : `<rect x="${String(x)}" y="${String(y)}" width="${String(w)}" height="${String(h)}" rx="${String(Math.min(w, h) * 0.12)}" fill="${fill}"/>`;
    const body = widgets.map((widget, index) => {
        const state = preview.widgets[index];
        return state === undefined ? "" : widget_markup(widget, state, style_of(widget));
    }).join("");
    const first = widgets[0];
    const overlays = overlays_markup(preview, first === undefined ? undefined : style_of(first));
    const svg = svg_element(`${String(x)} ${String(y)} ${String(w)} ${String(h)}`, class_name, `${background}${body}${overlays}`);
    svg.setAttribute("overflow", "hidden");
    return svg;
};
