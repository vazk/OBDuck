// What a style or palette change restyles (EDITOR_NOTES, "Changing the style or palette").
//
// The left panel's style and palette, and the inspector's, act on the selection when there is
// one: `selection_restyle()` changes the style records the selected widgets use, which redraws
// every widget that shares one, as the inspector always has ("Apply to this gauge only" gives a
// gauge a record of its own first). With nothing selected, `view_restyle()` restyles every gauge
// in the view in one step: a record only this view's widgets use is changed in place; the
// widgets of a record that other views share are pointed at one record in the new style, so the
// other views keep theirs.
//
// No widget field is changed. Both are pure: the editor session commits the plan.

import type { GaugeStyleBook } from "../catalogue/gauge_styles";
import type { GaugeStyleId } from "../domain/gauge_enums";
import type { DisplayDocument, GaugeStyle } from "../domain/model";
import type { EditorStyleUpdate } from "../editor/editor_session";
import { matching_record, next_free_id, style_record_for } from "./flow";

/** The records to change, and the widgets of the current view to point at another record. */
export interface RestylePlan {
    updates: { style_id: string; update: EditorStyleUpdate }[];
    assign: { record: GaugeStyle; widget_ids: string[] } | null;
}

/** A record's fields for `gauge_style` in `palette_id`: everything but its ID. */
export const restyle_update = (book: GaugeStyleBook, gauge_style: GaugeStyleId, palette_id: string): EditorStyleUpdate => {
    const next = style_record_for(book, gauge_style, palette_id, "");
    return {
        name: next.name,
        gauge_style: next.gauge_style,
        palette_id: next.palette_id,
        font_id: next.font_id,
        light_face: next.light_face,
        colors: next.colors
    };
};

/** The records the widgets `widget_ids` use, each changed to the style and palette. */
export const selection_restyle = (
    document: DisplayDocument,
    view_id: string,
    widget_ids: readonly string[],
    book: GaugeStyleBook,
    gauge_style: GaugeStyleId,
    palette_id: string
): RestylePlan => {
    const view = document.views.find((candidate) => candidate.id === view_id);
    const wanted = new Set(widget_ids);
    const records = [...new Set((view?.widgets ?? []).filter((widget) => wanted.has(widget.id)).map((widget) => widget.style_id))]
        .filter((id) => document.styles.some((style) => style.id === id));
    const update = restyle_update(book, gauge_style, palette_id);
    return { updates: records.map((style_id) => ({ style_id, update })), assign: null };
};

/** Every gauge of the view in the style and palette; other views keep their look. */
export const view_restyle = (
    document: DisplayDocument,
    view_id: string,
    book: GaugeStyleBook,
    gauge_style: GaugeStyleId,
    palette_id: string
): RestylePlan => {
    const view = document.views.find((candidate) => candidate.id === view_id);
    if (view === undefined || view.widgets.length === 0) {
        return { updates: [], assign: null };
    }
    const update = restyle_update(book, gauge_style, palette_id);
    const in_place: string[] = [];
    const moved: string[] = [];
    for (const style_id of new Set(view.widgets.map((widget) => widget.style_id))) {
        const elsewhere = document.views.some((other) => other.id !== view.id && other.widgets.some((widget) => widget.style_id === style_id));
        if (!elsewhere && document.styles.some((style) => style.id === style_id)) {
            in_place.push(style_id);
        } else {
            moved.push(...view.widgets.filter((widget) => widget.style_id === style_id).map((widget) => widget.id));
        }
    }
    const updates = in_place.map((style_id) => ({ style_id, update }));
    if (moved.length === 0) {
        return { updates, assign: null };
    }
    // The shared records' widgets join a record this view now has in the new style, or one the
    // layout already has, or a new one.
    const first_in_place = in_place[0];
    if (first_in_place !== undefined) {
        const record = document.styles.find((style) => style.id === first_in_place)!;
        return { updates, assign: { record: { ...record, ...update, colors: { ...record.colors, ...update.colors } } as GaugeStyle, widget_ids: moved } };
    }
    const candidate = style_record_for(book, gauge_style, palette_id, next_free_id(document, `${gauge_style}-${palette_id}`));
    return { updates, assign: { record: matching_record(document, candidate) ?? candidate, widget_ids: moved } };
};
