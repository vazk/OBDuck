import { describe, expect, it } from "vitest";

import type { DisplayDocument } from "../domain/model";
import { EditorSession } from "../editor/editor_session";
import { designer_guard } from "./guard";
import { selection_restyle, view_restyle } from "./restyle";
import { CONTEXT, custom_of, document_of, gauge_of, record_of } from "./test_support";

const BOOK = CONTEXT.styles;
const ROUNDED = record_of("rounded_ring", undefined, "rounded");
const OTHER = record_of("rounded_ring", undefined, "rounded-own");

const session_of = (document: DisplayDocument): EditorSession => new EditorSession(document, { guard: designer_guard(CONTEXT) });
const style_of = (document: DisplayDocument, widget_id: string) => {
    const widget = document.views.flatMap((view) => view.widgets).find((candidate) => candidate.id === widget_id)!;
    return document.styles.find((style) => style.id === widget.style_id)!;
};

describe("the left panel's style and palette", () => {
    it("restyles every gauge of the view in one step, in place when only this view uses the records", () => {
        const rim = gauge_of("rim_ring_centre", ROUNDED);
        const lamp = { ...custom_of("lamp", OTHER, { x: 183, y: 400, width: 100, height: 40 }), id: "lamp-1" };
        const document = document_of([...rim, lamp], [ROUNDED, OTHER]);
        const plan = view_restyle(document, "view-1", BOOK, "needle_dial", "chronograph");
        expect(plan.updates.map((update) => update.style_id)).toStrictEqual(["rounded", "rounded-own"]);
        expect(plan.assign).toBeNull();

        const session = session_of(document);
        expect(session.restyle(plan.updates, plan.assign)).toStrictEqual({ changed: true });
        const after = session.state().document;
        for (const widget of after.views[0]!.widgets) {
            expect([style_of(after, widget.id).gauge_style, style_of(after, widget.id).palette_id]).toStrictEqual(["needle_dial", "chronograph"]);
        }
        // No widget field changes.
        expect(after.views[0]!.widgets.map((widget) => ({ ...widget, style_id: "" }))).toStrictEqual(document.views[0]!.widgets.map((widget) => ({ ...widget, style_id: "" })));
        session.undo();
        expect(session.state().document).toStrictEqual(document);
    });

    it("leaves other views' look alone: a shared record's widgets in this view join the new style", () => {
        const rim = gauge_of("rim_ring_centre", ROUNDED);
        const base = document_of(rim, [ROUNDED]);
        const other_view = { id: "view-2", name: "Other", widgets: gauge_of("sweep_arc", ROUNDED, base) };
        const document: DisplayDocument = { ...base, views: [...base.views, other_view] };
        const plan = view_restyle(document, "view-1", BOOK, "needle_dial", "chronograph");
        expect(plan.updates).toStrictEqual([]);
        expect(plan.assign?.widget_ids).toStrictEqual(rim.map((widget) => widget.id));
        const session = session_of(document);
        expect(session.restyle(plan.updates, plan.assign).changed).toBe(true);
        const after = session.state().document;
        expect(style_of(after, rim[0]!.id).gauge_style).toBe("needle_dial");
        expect(style_of(after, other_view.widgets[0]!.id)).toStrictEqual(ROUNDED);
        expect(after.styles).toHaveLength(2);
    });

    it("with a gauge selected, restyles the records the selection uses, shared or its own", () => {
        const rim = gauge_of("rim_ring_centre", ROUNDED);
        const lamp = { ...custom_of("lamp", OTHER, { x: 183, y: 400, width: 100, height: 40 }), id: "lamp-1" };
        const document = document_of([...rim, lamp], [ROUNDED, OTHER]);
        const plan = selection_restyle(document, "view-1", [lamp.id], BOOK, "flat_block", "night_block");
        expect(plan.updates.map((update) => update.style_id)).toStrictEqual(["rounded-own"]);
        const session = session_of(document);
        session.restyle(plan.updates, plan.assign);
        const after = session.state().document;
        expect(style_of(after, lamp.id).gauge_style).toBe("flat_block");
        expect(style_of(after, rim[0]!.id)).toStrictEqual(ROUNDED);
    });

    it("does nothing to an empty view", () => {
        const document = document_of([], [ROUNDED]);
        expect(view_restyle(document, "view-1", BOOK, "needle_dial", "chronograph")).toStrictEqual({ updates: [], assign: null });
    });
});
