import { describe, expect, it } from "vitest";

import { EditorSession } from "../editor/editor_session";
import { customise } from "./flow";
import { designer_guard } from "./guard";
import { mode_switch, screen_mode } from "./screen_mode";
import { CONTEXT, custom_of, document_of, gauge_of, record_of } from "./test_support";

const STYLE = record_of("rounded_ring", undefined, "rounded");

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

