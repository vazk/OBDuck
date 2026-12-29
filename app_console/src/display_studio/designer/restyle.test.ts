import { describe, expect, it } from "vitest";

import { compile_display_document } from "../compiler/compile";
import type { DisplayDocument } from "../domain/model";
import { EditorSession } from "../editor/editor_session";
import { designer_guard } from "./guard";
import { layout_look, layout_record, layout_record_id, record_for_new_gauge, unify_look, unify_notice } from "./restyle";
import { CONTEXT, custom_of, document_of, gauge_of, record_of } from "./test_support";

const BOOK = CONTEXT.styles;
const ROUNDED = record_of("rounded_ring", undefined, "rounded");
const NEEDLE = record_of("needle_dial", "chronograph", "needle");
const FALLBACK = { gauge_style: "flat_block", palette_id: "night_block" } as const;

const session_of = (document: DisplayDocument): EditorSession => new EditorSession(document, { guard: designer_guard(CONTEXT) });

/** Two screens: "Road" with the rim ring in `road` and a lamp in `lamp`, "Temperatures" with the
 * quad split in `temperatures`. */
const two_screens = (road = ROUNDED, lamp = ROUNDED, temperatures = ROUNDED): DisplayDocument => {
    const rim = gauge_of("rim_ring_centre", road);
    const light = { ...custom_of("lamp", lamp, { x: 183, y: 400, width: 100, height: 40 }), id: "lamp-1" };
    const base = document_of([...rim, light], [...new Set([road, lamp, temperatures])]);
    return {
        ...base,
        views: [
            { ...base.views[0]!, name: "Road" },
            { id: "view-2", name: "Temperatures", widgets: gauge_of("quad_split", temperatures, base) }
        ]
    };
};

const looks_of = (document: DisplayDocument): string[] => [...new Set(document.views.flatMap((view) => view.widgets).map((widget) => {
    const record = document.styles.find((style) => style.id === widget.style_id)!;
    return `${record.id}:${record.gauge_style}/${record.palette_id}`;
}))];

describe("the layout's one look", () => {
    it("is the first gauge's record on any screen, or the fallback while the layout has no gauge", () => {
        const document = two_screens();
        const first_empty: DisplayDocument = { ...document, views: [{ ...document.views[0]!, widgets: [] }, document.views[1]!] };
        expect(layout_look(first_empty, FALLBACK)).toStrictEqual({ gauge_style: "rounded_ring", palette_id: ROUNDED.palette_id });
        const empty: DisplayDocument = { ...document, views: document.views.map((view) => ({ ...view, widgets: [] })) };
        expect(layout_look(empty, FALLBACK)).toStrictEqual(FALLBACK);
    });

    it("a Look change restyles every gauge and component on every screen in one step, keeping the record's ID", () => {
        const document = two_screens();
        const session = session_of(document);
        expect(session.restyle_layout(layout_record(document, BOOK, "needle_dial", "chronograph"))).toStrictEqual({ changed: true });
        const after = session.state().document;
        expect(looks_of(after)).toStrictEqual(["rounded:needle_dial/chronograph"]);
        expect(after.styles).toHaveLength(1);
        // No other widget field changes.
        const without_style = (views: DisplayDocument["views"]) => views.map((view) => view.widgets.map((widget) => ({ ...widget, style_id: "" })));
        expect(without_style(after.views)).toStrictEqual(without_style(document.views));
        session.undo();
        expect(session.state().document).toStrictEqual(document);
    });

    it("a gauge added takes the layout's record; on a layout with no gauge, a record in the chosen look", () => {
        const document = two_screens();
        expect(record_for_new_gauge(document, BOOK, { gauge_style: "needle_dial", palette_id: "chronograph" })).toStrictEqual({ style: ROUNDED, is_new: false });
        const empty: DisplayDocument = { ...document, views: document.views.map((view) => ({ ...view, widgets: [] })) };
        const fresh = record_for_new_gauge(empty, BOOK, { gauge_style: "needle_dial", palette_id: "chronograph" });
        expect([fresh.is_new, fresh.style.gauge_style, fresh.style.palette_id]).toStrictEqual([true, "needle_dial", "chronograph"]);
        expect(record_for_new_gauge(empty, BOOK, { gauge_style: "rounded_ring", palette_id: ROUNDED.palette_id })).toStrictEqual({ style: ROUNDED, is_new: false });
    });

    it("a pasted gauge takes the layout's record, whichever record it was copied in", () => {
        // A copy made before the layout had its record: a number still on another.
        const base = document_of(gauge_of("rim_ring_centre", ROUNDED), [ROUNDED, NEEDLE]);
        const number = { ...custom_of("number", NEEDLE, { x: 150, y: 170, width: 166, height: 120 }), id: "number-1" };
        const session = session_of({ ...base, views: [...base.views, { id: "view-2", name: "Temperatures", widgets: [number] }] });
        session.select_view("view-2");
        session.select_widgets(["number-1"]);
        session.copy_selection();
        expect(layout_record_id(session.state().document)).toBe("rounded");
        expect(session.paste(layout_record_id(session.state().document))).toStrictEqual({ changed: true });
        const pasted = new Set(session.state().selected_widget_ids);
        expect(new Set(session.state().document.views[1]!.widgets.filter((widget) => pasted.has(widget.id)).map((widget) => widget.style_id))).toStrictEqual(new Set(["rounded"]));
    });
});

describe("a document with more than one look, opened", () => {
    it("is brought to its first gauge's record, and the notice names each screen's gauges that changed", () => {
        const flat = record_of("flat_block", undefined, "flat");
        const mixed = two_screens(ROUNDED, flat, NEEDLE);
        const unified = unify_look(mixed);
        expect(looks_of(unified.document)).toStrictEqual([`rounded:rounded_ring/${ROUNDED.palette_id}`]);
        expect(unified.document.styles).toStrictEqual([ROUNDED]);
        // The quad split is one gauge of several widgets.
        expect(unified.changes.map(({ view_name, gauges, from }) => [view_name, gauges, from.id])).toStrictEqual([["Road", 1, "flat"], ["Temperatures", 1, "needle"]]);
        expect(unify_notice(unified)).toBe(
            `A layout has one style and one palette: every gauge is now ${ROUNDED.name}. 1 gauge on "Road" was ${flat.name}; 1 gauge on "Temperatures" was ${NEEDLE.name}.`);
    });

    it("drops records that look the same or that no gauge uses without a notice, and leaves a unified layout as it is", () => {
        const twin = { ...ROUNDED, id: "rounded-twin" };
        const unused = record_of("tick_scale", undefined, "unused");
        const base = two_screens(ROUNDED, twin, ROUNDED);
        const quiet = unify_look({ ...base, styles: [...base.styles, unused] });
        expect([quiet.document.styles, quiet.changes, unify_notice(quiet)]).toStrictEqual([[ROUNDED], [], null]);
        const done = two_screens();
        expect(unify_look(done).document).toBe(done);
    });

    it("compiles to one style record where the document as it was gives one for each look", () => {
        const mixed = two_screens(ROUNDED, record_of("flat_block", undefined, "flat"), NEEDLE);
        const styles_of = (document: DisplayDocument): number => {
            const result = compile_display_document(document, { signals: CONTEXT.signals });
            if (!result.ok) {
                throw new Error(result.issues[0]?.message);
            }
            return result.ir.styles.length;
        };
        expect([styles_of(mixed), styles_of(unify_look(mixed).document)]).toStrictEqual([3, 1]);
    });
});
