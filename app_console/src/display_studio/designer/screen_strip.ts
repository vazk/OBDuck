// The layout's screens side by side, in swipe order (the owner's decision 2, 2026-12-28): the
// selected screen full size and editable in the centre, up to `side` neighbours smaller on each
// side, a count of the ones beyond them, and "+" after the last to add a screen.
//
// Pure: the renderer draws what this returns and binds its clicks.

import type { DisplayDocument } from "../domain/model";

/** One screen in the strip. */
export interface ScreenEntry {
    view_id: string;
    name: string;
    /** Its place in swipe order, from 0. */
    index: number;
    /** How many widgets it holds. */
    widgets: number;
}

export interface ScreenStrip {
    /** The neighbours shown before the selected screen, in swipe order, nearest last. */
    before: ScreenEntry[];
    /** How many earlier screens are not shown, and the one a click on their count selects. */
    hidden_before: { count: number; next: string | null };
    selected: ScreenEntry;
    /** The neighbours shown after the selected screen, in swipe order, nearest first. */
    after: ScreenEntry[];
    hidden_after: { count: number; next: string | null };
    /** Whether "+" may add a screen: false at the layout's limit. */
    can_add: boolean;
    /** How many screens the layout has. */
    total: number;
}

/**
 * The strip for `document` with `selected_view_id` in the centre and at most `side` neighbours on
 * each side. A selected ID the layout does not have falls back to its first screen.
 */
export const screen_strip = (document: DisplayDocument, selected_view_id: string, side: number, view_limit: number): ScreenStrip => {
    const entries: ScreenEntry[] = document.views.map((view, index) => ({ view_id: view.id, name: view.name, index, widgets: view.widgets.length }));
    if (entries.length === 0) {
        throw new Error("a layout has at least one screen");
    }
    const at = Math.max(0, entries.findIndex((entry) => entry.view_id === selected_view_id));
    const shown = Math.max(0, Math.floor(side));
    const first = Math.max(0, at - shown);
    const last = Math.min(entries.length - 1, at + shown);
    return {
        before: entries.slice(first, at),
        hidden_before: { count: first, next: first > 0 ? entries[first - 1]!.view_id : null },
        selected: entries[at]!,
        after: entries.slice(at + 1, last + 1),
        hidden_after: { count: entries.length - 1 - last, next: last < entries.length - 1 ? entries[last + 1]!.view_id : null },
        can_add: entries.length < view_limit,
        total: entries.length
    };
};

/** The screen `step` places from `view_id` in swipe order, or null past either end. */
export const adjacent_screen = (document: DisplayDocument, view_id: string, step: number): string | null => {
    const at = document.views.findIndex((view) => view.id === view_id);
    if (at < 0) {
        return null;
    }
    return document.views[at + step]?.id ?? null;
};

/** How many neighbours fit beside the selected screen in a centre `width` px wide. */
export const neighbours_that_fit = (width: number): number => (width >= 1000 ? 2 : width >= 400 ? 1 : 0);

/** What stands beside the selected screen: a neighbour, a count of the hidden ones, or "+". */
export type StripItem = "screen" | "more" | "add";

/** The room the strip's sides take, and so what the selected screen is left. */
export interface StripRoom {
    /** Below 640 px the neighbours and "+" are drawn smaller. */
    compact: boolean;
    /** Each side's width in CSS px, gaps included. */
    before_px: number;
    after_px: number;
    /** Whether both sides keep the wider side's room, so the selected screen stays centred:
     * only when that still leaves it its full size. */
    centred: boolean;
    /** The width the sides take from the centre. */
    reserve_px: number;
}

const ITEM_PX: Readonly<Record<StripItem, readonly [number, number]>> = {
    // [wide, compact]: a neighbour's button, a count, "+".
    screen: [96, 64],
    more: [40, 40],
    add: [44, 32]
};

/**
 * The room the sides of a centre `width` px wide take, with `before` and `after` beside a selected
 * screen whose full size is `panel_px`.
 */
export const strip_room = (width: number, before: readonly StripItem[], after: readonly StripItem[], panel_px: number): StripRoom => {
    const compact = width < 640;
    const gap = compact ? 10 : 14;
    const side = (items: readonly StripItem[]): number => items.reduce((sum, item) => sum + ITEM_PX[item][compact ? 1 : 0] + gap, 0);
    const before_px = side(before);
    const after_px = side(after);
    const centred = 2 * Math.max(before_px, after_px) + panel_px + 48 <= width;
    return { compact, before_px, after_px, centred, reserve_px: centred ? 2 * Math.max(before_px, after_px) : before_px + after_px };
};
