// A screen's mode (EDITOR_NOTES, "Two modes").
//
// A screen is filled one of two ways, never both: "Gauge types", where one predefined gauge is the
// screen's gauge, or "Custom", where the user composes components. The mode is read from what the
// screen holds, so undo brings it back with the widgets; only an empty screen keeps the mode the
// user chose. Switching a screen that holds anything discards it, after asking.
//
// Every function is pure.

import type { DisplayView } from "../domain/model";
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
