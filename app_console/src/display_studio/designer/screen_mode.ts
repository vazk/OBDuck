// A screen's mode and look (EDITOR_NOTES, "Two modes" and "Changing the style or palette").
//
// A screen is filled one of two ways, never both: "Gauge types", where one predefined gauge is the
// screen's gauge, or "Custom", where the user composes components. The mode is read from what the
// screen holds, so undo brings it back with the widgets; only an empty screen keeps the mode the
// user chose. Switching a screen that holds anything discards it, after asking.
//
// The look (style and palette) belongs to the screen: the Design column's Look shows the first
// widget's record, or with an empty screen the look new gauges take.
//
// Every function is pure.

import type { GaugeStyleId } from "../domain/gauge_enums";
import type { DisplayDocument, DisplayView } from "../domain/model";
import { view_gauges } from "./placement";

export type ScreenMode = "types" | "custom";

/** What switching a screen's mode does. */
export type ModeSwitch =
    /** Already in that mode. */
    | { action: "none" }
    /** The screen is empty: only the chosen mode changes. */
    | { action: "switch" }
    /** The screen holds gauges or components: they are discarded, after asking, in one undo step. */
    | { action: "discard"; widgets: number };

/**
 * The screen's mode: one predefined gauge and nothing else is "types"; anything else it holds is
 * a composition, "custom". An empty screen is in the mode the user chose, "types" by default.
 */
export const screen_mode = (view: DisplayView, chosen?: ScreenMode): ScreenMode => {
    const gauges = view_gauges(view);
    if (gauges.length === 0) {
        return chosen ?? "types";
    }
    return gauges.length === 1 && gauges[0]!.every((widget) => widget.type_group !== undefined) ? "types" : "custom";
};

/** What choosing `next` for the screen does. */
export const mode_switch = (view: DisplayView, chosen: ScreenMode | undefined, next: ScreenMode): ModeSwitch => {
    if (screen_mode(view, chosen) === next) {
        return { action: "none" };
    }
    return view.widgets.length === 0 ? { action: "switch" } : { action: "discard", widgets: view.widgets.length };
};

/** A look: a style and one of the palettes. */
export interface ScreenLook {
    gauge_style: GaugeStyleId;
    palette_id: string;
}

/** The screen's look: its first widget's record's, or `fallback` when it has none. */
export const screen_look = (document: DisplayDocument, view: DisplayView, fallback: ScreenLook): ScreenLook => {
    for (const widget of view.widgets) {
        const record = document.styles.find((style) => style.id === widget.style_id);
        if (record !== undefined) {
            return { gauge_style: record.gauge_style, palette_id: record.palette_id };
        }
    }
    return fallback;
};
