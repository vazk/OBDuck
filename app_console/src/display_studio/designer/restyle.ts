// A layout's one style and one palette (D-103; EDITOR_NOTES, "One style and one palette").
//
// Every gauge and component on every screen points at one style record, so the layout has one
// look. The Design column's Look shows it and sets it, whatever is selected: `layout_record()` is
// the record in the new look, keeping the record's ID, and the editor session points every widget
// at it in one step. A gauge added later takes the same record (`record_for_new_gauge()`, and
// `layout_record_id()` for a pasted one). A document that holds more than one record is brought to
// its first gauge's when it is opened: `unify_look()` does that, and `unify_notice()` names what
// changed.
//
// No widget field but `style_id` is changed. Every function is pure.

import type { GaugeStyleBook } from "../catalogue/gauge_styles";
import type { GaugeStyleId } from "../domain/gauge_enums";
import type { DisplayDocument, GaugeStyle } from "../domain/model";
import { compiled_style_key } from "../domain/validation";
import { matching_record, next_free_id, style_record_for } from "./flow";
import { view_gauges } from "./placement";

/** A look: a style and one of the palettes. */
export interface LayoutLook {
    gauge_style: GaugeStyleId;
    palette_id: string;
}

/** The record of the layout's first widget that has one, in screen and layer order. */
const first_record = (document: DisplayDocument): GaugeStyle | undefined => {
    for (const widget of document.views.flatMap((view) => view.widgets)) {
        const record = document.styles.find((style) => style.id === widget.style_id);
        if (record !== undefined) {
            return record;
        }
    }
    return undefined;
};

/** The ID of the record every gauge of the layout points at, which a pasted gauge takes too; none
 * while it has no gauge. */
export const layout_record_id = (document: DisplayDocument): string | undefined => first_record(document)?.id;

/** The layout's look: its first gauge's record's, or `fallback` while it has no gauge. */
export const layout_look = (document: DisplayDocument, fallback: LayoutLook): LayoutLook => {
    const record = first_record(document);
    return record === undefined ? fallback : { gauge_style: record.gauge_style, palette_id: record.palette_id };
};

/**
 * The record a gauge added to the layout points at: the layout's own while it has a gauge, so the
 * new gauge takes its look. With no gauge, a record in `look`: the document's own when one compiles
 * the same, else a new one.
 */
export const record_for_new_gauge = (document: DisplayDocument, book: GaugeStyleBook, look: LayoutLook): { style: GaugeStyle; is_new: boolean } => {
    const own = first_record(document);
    if (own !== undefined) {
        return { style: own, is_new: false };
    }
    const record = style_record_for(book, look.gauge_style, look.palette_id, next_free_id(document, `${look.gauge_style}-${look.palette_id}`));
    const existing = matching_record(document, record);
    return existing === undefined ? { style: record, is_new: true } : { style: existing, is_new: false };
};

/** The layout's one record in `gauge_style` and `palette_id`: its first gauge's record with the
 * new look's fields, so its ID stays; a new record when the layout has no gauge. */
export const layout_record = (document: DisplayDocument, book: GaugeStyleBook, gauge_style: GaugeStyleId, palette_id: string): GaugeStyle =>
    style_record_for(book, gauge_style, palette_id, first_record(document)?.id ?? next_free_id(document, `${gauge_style}-${palette_id}`));

/** Gauges of one screen that were drawn in another record before the layout was given one. */
export interface LookChange {
    view_name: string;
    gauges: number;
    /** The record they had. */
    from: GaugeStyle;
}

export interface UnifiedLook {
    /** The document with one record; the same object when it already had one. */
    document: DisplayDocument;
    changes: LookChange[];
}

/**
 * `document` with one record: its first gauge's, which every widget on every screen then points
 * at, the other records dropped. `changes` lists, by screen and the record they had, the gauges
 * that were drawn differently; a record that compiles the same in the same palette is no change.
 * A layout with no gauge is left as it is.
 */
export const unify_look = (document: DisplayDocument): UnifiedLook => {
    const record = first_record(document);
    if (record === undefined) {
        return { document, changes: [] };
    }
    const key = compiled_style_key(record);
    const records = new Map(document.styles.map((style) => [style.id, style] as const));
    const changes: LookChange[] = [];
    for (const view of document.views) {
        const counts = new Map<GaugeStyle, number>();
        for (const gauge of view_gauges(view)) {
            const other = gauge.map((widget) => records.get(widget.style_id))
                .find((style) => style !== undefined && (compiled_style_key(style) !== key || style.palette_id !== record.palette_id));
            if (other !== undefined) {
                counts.set(other, (counts.get(other) ?? 0) + 1);
            }
        }
        changes.push(...[...counts].map(([from, gauges]) => ({ view_name: view.name, gauges, from })));
    }
    const unified = document.styles.length === 1 && document.views.every((view) => view.widgets.every((widget) => widget.style_id === record.id));
    if (unified) {
        return { document, changes };
    }
    return {
        document: {
            ...document,
            views: document.views.map((view) => ({ ...view, widgets: view.widgets.map((widget) => ({ ...widget, style_id: record.id })) })),
            styles: [record]
        },
        changes
    };
};

/** The notice for a layout brought to one look, naming it and what had another; null when no
 * gauge looks different. */
export const unify_notice = (unified: UnifiedLook): string | null => {
    const record = unified.document.styles[0];
    if (record === undefined || unified.changes.length === 0) {
        return null;
    }
    const changed = unified.changes.map(({ view_name, gauges, from }) => {
        const was = gauges === 1 ? "was" : "were";
        const look = from.name === record.name ? "drawn in other colours" : from.name;
        return `${String(gauges)} gauge${gauges === 1 ? "" : "s"} on "${view_name}" ${was} ${look}`;
    });
    return `A layout has one style and one palette: every gauge is now ${record.name}. ${changed.join("; ")}.`;
};
