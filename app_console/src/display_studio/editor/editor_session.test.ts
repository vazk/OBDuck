import { describe, expect, it } from "vitest";

import { create_display_document } from "../domain/defaults";
import type { DisplayDocument, GaugeInstance } from "../domain/model";
import { DISPLAY_PROFILE_IDS, type DisplayProfileId } from "../domain/profiles";
import { EditorSession } from "./editor_session";

const widget = (id: string, x: number, y: number, width = 100, height = 100): GaugeInstance => ({
    id,
    kind: "number",
    style_id: "technical-number",
    label: id.toUpperCase(),
    signal: { signal_name: "engine_rpm", expected_unit: "rpm" },
    scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
    bounds: { x, y, width, height }
});

const document_with = (
    widgets: readonly GaugeInstance[],
    profile_id: DisplayProfileId = DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601
): DisplayDocument => {
    const document = create_display_document({
        id: "editor",
        name: "Editor test",
        display_profile_id: profile_id
    });
    return {
        ...document,
        views: [{ ...document.views[0]!, widgets }]
    };
};

describe("EditorSession", () => {
    it("adds a widget as the top layer and returns isolated state", () => {
        const session = new EditorSession(document_with([widget("first", 0, 0)]));

        expect(session.add_widget(widget("second", 120, 0))).toEqual({ changed: true });
        const state = session.state();
        expect(state.document.views[0]!.widgets.map((item) => item.id)).toEqual(["first", "second"]);
        expect(state.selected_widget_ids).toEqual(["second"]);

        state.document.views[0]!.widgets[0]!.bounds.x = 300;
        expect(session.state().document.views[0]!.widgets[0]!.bounds.x).toBe(0);
    });

    it("snaps a multi-selection as a group and preserves relative placement", () => {
        const session = new EditorSession(document_with([
            widget("left", 3, 5),
            widget("right", 123, 5)
        ]), { grid_size_px: 10 });
        session.select_widgets(["right", "left"]);

        expect(session.move_selection(14, 16)).toEqual({ changed: true });
        const widgets = session.state().document.views[0]!.widgets;
        expect(widgets.map((item) => item.bounds)).toEqual([
            { x: 20, y: 20, width: 100, height: 100 },
            { x: 140, y: 20, width: 100, height: 100 }
        ]);
        expect(widgets[1]!.bounds.x - widgets[0]!.bounds.x).toBe(120);
    });

    it("clamps group movement to the portrait panel without collapsing spacing", () => {
        const session = new EditorSession(
            document_with(
                [widget("top", 20, 20), widget("bottom", 20, 140)],
                DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V2
            ),
            { grid_size_px: 1 }
        );
        session.select_widgets(["top", "bottom"]);

        expect(session.move_selection(999, 999)).toEqual({ changed: true });
        const widgets = session.state().document.views[0]!.widgets;
        expect(widgets.map((item) => item.bounds)).toEqual([
            { x: 180, y: 236, width: 100, height: 100 },
            { x: 180, y: 356, width: 100, height: 100 }
        ]);
    });

    it("copies in layer order and pastes unique widgets as one undoable edit", () => {
        const session = new EditorSession(document_with([
            widget("lower", 0, 0),
            widget("upper", 120, 0)
        ]));
        session.select_widgets(["upper", "lower"]);

        expect(session.copy_selection()).toBe(2);
        expect(session.paste()).toEqual({ changed: true });
        const pasted_state = session.state();
        expect(pasted_state.document.views[0]!.widgets.map((item) => item.id)).toEqual([
            "lower",
            "upper",
            "lower-copy-1",
            "upper-copy-2"
        ]);
        expect(pasted_state.selected_widget_ids).toEqual(["lower-copy-1", "upper-copy-2"]);
        expect(pasted_state.document.views[0]!.widgets.slice(2).map((item) => item.bounds)).toEqual([
            { x: 12, y: 12, width: 100, height: 100 },
            { x: 132, y: 12, width: 100, height: 100 }
        ]);

        expect(session.undo()).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets).toHaveLength(2);
        expect(session.redo()).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets).toHaveLength(4);
    });

    it("deletes only selected widgets and restores selection on undo", () => {
        const session = new EditorSession(document_with([
            widget("keep", 0, 0),
            widget("remove", 120, 0)
        ]));
        session.select_widgets(["remove"]);

        expect(session.delete_selection()).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets.map((item) => item.id)).toEqual(["keep"]);
        expect(session.undo()).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets.map((item) => item.id)).toEqual(["keep", "remove"]);
        expect(session.state().selected_widget_ids).toEqual(["remove"]);
    });

    it("rejects invalid edits without adding history", () => {
        const session = new EditorSession(document_with([widget("existing", 0, 0)]));

        expect(session.add_widget(widget("existing", 120, 0))).toEqual({
            changed: false,
            reason: "duplicate_widget_id"
        });
        expect(session.add_widget(widget("outside", 450, 450))).toEqual({
            changed: false,
            reason: "bounds_invalid"
        });
        expect(session.delete_selection()).toEqual({ changed: false, reason: "no_selection" });
        expect(session.paste()).toEqual({ changed: false, reason: "clipboard_empty" });
        expect(session.undo()).toEqual({ changed: false, reason: "nothing_to_undo" });
        expect(session.state().can_undo).toBe(false);
    });
});
