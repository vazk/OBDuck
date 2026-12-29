import { describe, expect, it } from "vitest";

import type { DisplayDocument } from "../domain/model";
import { EditorSession } from "../editor/editor_session";
import { customise } from "./flow";
import { designer_guard } from "./guard";
import { view_restyle } from "./restyle";
import { mode_switch, screen_look, screen_mode } from "./screen_mode";
import { CONTEXT, custom_of, document_of, gauge_of, record_of } from "./test_support";

const STYLE = record_of("rounded_ring", undefined, "rounded");
const FALLBACK = { gauge_style: "needle_dial", palette_id: "chronograph" } as const;

describe("a screen's mode", () => {
    it("is Gauge types for one predefined gauge, Custom for components or several gauges, and the chosen one when empty", () => {
        const rim = gauge_of("rim_ring_centre", STYLE);
        expect(screen_mode(document_of(rim, [STYLE]).views[0]!)).toBe("types");
        expect(screen_mode(document_of(rim, [STYLE]).views[0]!, "custom")).toBe("types");
        const dial = custom_of("dial", STYLE, { x: 20, y: 20, width: 200, height: 200 });
        expect(screen_mode(document_of([dial], [STYLE]).views[0]!)).toBe("custom");
        // A predefined gauge with a component beside it is a composition.
        expect(screen_mode(document_of([...rim, { ...dial, id: "dial-9" }], [STYLE]).views[0]!)).toBe("custom");
        const empty = document_of([], [STYLE]).views[0]!;
        expect(screen_mode(empty)).toBe("types");
        expect(screen_mode(empty, "custom")).toBe("custom");
    });

    it("Customise turns the screen's gauge into components, so the screen is Custom", () => {
        const rim = gauge_of("rim_ring_centre", STYLE);
        const view = document_of(customise(rim), [STYLE]).views[0]!;
        expect(screen_mode(view)).toBe("custom");
        expect(view.widgets).toHaveLength(rim.length);
    });

    it("switching asks before discarding what the screen holds, and does nothing in the same mode", () => {
        const rim = gauge_of("rim_ring_centre", STYLE);
        const full = document_of(rim, [STYLE]).views[0]!;
        expect(mode_switch(full, undefined, "types")).toStrictEqual({ action: "none" });
        expect(mode_switch(full, undefined, "custom")).toStrictEqual({ action: "discard", widgets: rim.length });
        const empty = document_of([], [STYLE]).views[0]!;
        expect(mode_switch(empty, undefined, "custom")).toStrictEqual({ action: "switch" });
        expect(mode_switch(empty, "custom", "custom")).toStrictEqual({ action: "none" });
        expect(mode_switch(empty, "custom", "types")).toStrictEqual({ action: "switch" });
    });

    it("discarding is one undo step that brings the gauge, and so the mode, back", () => {
        const rim = gauge_of("rim_ring_centre", STYLE);
        const document = document_of(rim, [STYLE]);
        const session = new EditorSession(document, { guard: designer_guard(CONTEXT) });
        session.select_widgets(rim.map((widget) => widget.id));
        expect(session.delete_selection().changed).toBe(true);
        expect(screen_mode(session.state().document.views[0]!, "custom")).toBe("custom");
        session.undo();
        expect(screen_mode(session.state().document.views[0]!, "custom")).toBe("types");
    });
});

describe("a screen's look", () => {
    it("is the first widget's record, or the fallback on an empty screen", () => {
        const document = document_of(gauge_of("rim_ring_centre", STYLE), [STYLE]);
        expect(screen_look(document, document.views[0]!, FALLBACK)).toStrictEqual({ gauge_style: "rounded_ring", palette_id: STYLE.palette_id });
        const empty = document_of([], [STYLE]);
        expect(screen_look(empty, empty.views[0]!, FALLBACK)).toStrictEqual(FALLBACK);
    });

    it("a Look change restyles the whole screen, gauges and components alike, and no other screen", () => {
        const own = record_of("rounded_ring", undefined, "rounded-own");
        const rim = gauge_of("rim_ring_centre", STYLE);
        const lamp = { ...custom_of("lamp", own, { x: 183, y: 400, width: 100, height: 40 }), id: "lamp-1" };
        const base = document_of([...rim, lamp], [STYLE, own]);
        const other = { id: "view-2", name: "Other", widgets: gauge_of("sweep_arc", STYLE, base) };
        const document: DisplayDocument = { ...base, views: [...base.views, other] };
        const plan = view_restyle(document, "view-1", CONTEXT.styles, FALLBACK.gauge_style, FALLBACK.palette_id);
        const session = new EditorSession(document, { guard: designer_guard(CONTEXT) });
        expect(session.restyle(plan.updates, plan.assign).changed).toBe(true);
        const after = session.state().document;
        for (const widget of after.views[0]!.widgets) {
            const record = after.styles.find((style) => style.id === widget.style_id)!;
            expect([record.gauge_style, record.palette_id]).toStrictEqual([FALLBACK.gauge_style, FALLBACK.palette_id]);
        }
        expect(screen_look(after, after.views[0]!, { gauge_style: "flat_block", palette_id: "x" })).toStrictEqual(FALLBACK);
        expect(screen_look(after, after.views[1]!, FALLBACK)).toStrictEqual({ gauge_style: "rounded_ring", palette_id: STYLE.palette_id });
        session.undo();
        expect(session.state().document).toStrictEqual(document);
    });
});
