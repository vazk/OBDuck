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

/** What stands beside the selected screen: a neighbour, a count of the hidden ones, or "+". */
export type StripItem = "screen" | "more" | "add";

/** The room the strip's sides take, and so what the selected screen is left. */
export interface StripRoom {
    /** Below 640 px the counts and "+" are drawn smaller. */
    compact: boolean;
    /** A neighbour's face across, in CSS px; 0 with no neighbour shown. */
    face_px: number;
    /** Each side's width in CSS px, gaps included. */
    before_px: number;
    after_px: number;
    /** Whether both sides keep the wider side's room, so the selected screen stays centred:
     * only when that still leaves it its full size. */
    centred: boolean;
    /** The width the sides take from the centre. */
    reserve_px: number;
}

/** The most neighbours shown on each side. */
const MOST_NEIGHBOURS = 2;

/** A neighbour's face as a share of the selected screen's full size: half while there is room,
 * down to a third for the last neighbour on each side before it goes, and never under the floor. */
const NEIGHBOUR_SHARE = { most: 0.5, least: 1 / 3 };
const FACE_FLOOR_PX = 80;

/** A neighbour's button is its face and 4 px either side. */
const THUMB_PAD_PX = 8;

const ITEM_PX: Readonly<Record<Exclude<StripItem, "screen">, readonly [number, number]>> = {
    // [wide, compact]: a count, "+".
    more: [40, 40],
    add: [44, 32]
};

/** What the selected screen and its sides leave of the centre: the workbench's padding. */
const MARGIN_PX = 48;

const is_compact = (width: number): boolean => width < 640;

/** A side's width as `faces * face + fixed`: its neighbours' faces, and the rest with the gaps. A
 * count and "+" on the same side share one column, the count above. */
const side_terms = (width: number, items: readonly StripItem[]): { faces: number; fixed: number } => {
    const gap = is_compact(width) ? 10 : 14;
    const at = is_compact(width) ? 1 : 0;
    const stacked = items.includes("more") && items.includes("add");
    return items.reduce((sum, item) => {
        if (item === "screen") {
            return { faces: sum.faces + 1, fixed: sum.fixed + THUMB_PAD_PX + gap };
        }
        if (item === "more" && stacked) {
            return sum;
        }
        const px = stacked ? Math.max(ITEM_PX.more[at], ITEM_PX.add[at]) : ITEM_PX[item][at];
        return { faces: sum.faces, fixed: sum.fixed + px + gap };
    }, { faces: 0, fixed: 0 });
};

/** What stands either side of the selected screen: the counts, the neighbours, and "+" after. */
export const strip_items = (strip: ScreenStrip): { before: StripItem[]; after: StripItem[] } => ({
    before: [...(strip.hidden_before.count > 0 ? ["more" as const] : []), ...strip.before.map(() => "screen" as const)],
    after: [...strip.after.map(() => "screen" as const), ...(strip.hidden_after.count > 0 ? ["more" as const] : []), "add"]
});

/**
 * The room the sides of a centre `width` px wide take, with `before` and `after` beside a selected
 * screen whose full size is `panel_px`, each neighbour's face `face_px` across.
 */
export const strip_room = (width: number, before: readonly StripItem[], after: readonly StripItem[], panel_px: number, face_px: number): StripRoom => {
    const side = (items: readonly StripItem[]): number => {
        const terms = side_terms(width, items);
        return terms.faces * face_px + terms.fixed;
    };
    const before_px = side(before);
    const after_px = side(after);
    const centred = 2 * Math.max(before_px, after_px) + panel_px + MARGIN_PX <= width;
    return {
        compact: is_compact(width), face_px, before_px, after_px, centred,
        reserve_px: centred ? 2 * Math.max(before_px, after_px) : before_px + after_px
    };
};

/** The largest neighbour face that leaves the selected screen centred at its full size; below 0
 * when even the counts and "+" do not. */
const largest_face = (width: number, before: readonly StripItem[], after: readonly StripItem[], panel_px: number): number => {
    const half = (width - panel_px - MARGIN_PX) / 2;
    return [side_terms(width, before), side_terms(width, after)].reduce((largest, terms) => {
        if (terms.fixed > half) {
            return -1;
        }
        return terms.faces === 0 ? largest : Math.min(largest, Math.floor((half - terms.fixed) / terms.faces));
    }, Number.POSITIVE_INFINITY);
};

/** The strip and the room it takes. */
export interface StripFit {
    strip: ScreenStrip;
    room: StripRoom;
}

/**
 * The strip for `document` in a centre `width` px wide, with the selected screen `panel_px` across
 * at its full size and centred. Fewer neighbours before smaller ones: two on each side only at half
 * the selected screen's size, one on each side from half down to a third, then none, and the
 * counts stand for them. Only when the counts and "+" alone do not fit does the selected screen
 * give up room, and it is then no longer centred.
 */
export const fit_strip = (document: DisplayDocument, selected_view_id: string, view_limit: number, width: number, panel_px: number): StripFit => {
    const most = Math.round(panel_px * NEIGHBOUR_SHARE.most);
    const least = Math.min(most, Math.max(FACE_FLOOR_PX, Math.round(panel_px * NEIGHBOUR_SHARE.least)));
    for (let side = MOST_NEIGHBOURS; side >= 1; side -= 1) {
        const strip = screen_strip(document, selected_view_id, side, view_limit);
        if (strip.before.length + strip.after.length === 0) {
            break;
        }
        const { before, after } = strip_items(strip);
        const face = largest_face(width, before, after, panel_px);
        if (face >= (side === 1 ? least : most)) {
            return { strip, room: strip_room(width, before, after, panel_px, Math.min(most, face)) };
        }
    }
    const strip = screen_strip(document, selected_view_id, 0, view_limit);
    const { before, after } = strip_items(strip);
    return { strip, room: strip_room(width, before, after, panel_px, 0) };
};
