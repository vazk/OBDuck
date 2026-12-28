import { describe, expect, it } from "vitest";

import { create_display_document, DEFAULT_GAUGE_STYLE_ID, single_channel_widget } from "../domain/defaults";
import type { DisplayDocument, GaugeInstance } from "../domain/model";
import { DISPLAY_PROFILE_IDS, type DisplayProfileId } from "../domain/profiles";
import { EditorSession } from "./editor_session";

const widget = (id: string, x: number, y: number, width = 100, height = 100): GaugeInstance => single_channel_widget({
    id,
    kind: "number",
    label: id.toUpperCase(),
    signal_name: "engine_rpm",
    source_unit: "rpm",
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

    it("clamps group movement to the panel without collapsing spacing", () => {
        const session = new EditorSession(
            document_with(
                [widget("top", 20, 20), widget("bottom", 20, 140)],
                DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300
            ),
            { grid_size_px: 1 }
        );
        session.select_widgets(["top", "bottom"]);

        expect(session.move_selection(999, 999)).toEqual({ changed: true });
        const widgets = session.state().document.views[0]!.widgets;
        expect(widgets.map((item) => item.bounds)).toEqual([
            { x: 366, y: 246, width: 100, height: 100 },
            { x: 366, y: 366, width: 100, height: 100 }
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

    it("updates inspector fields as one undoable edit and rejects out-of-panel bounds", () => {
        const session = new EditorSession(document_with([widget("editable", 0, 0)]));
        session.select_widgets(["editable"]);

        expect(session.update_widget("editable", {
            channel: { label: "Speed", signal_name: "vehicle_speed", source_unit: "kph", unit: "kph", scale: { maximum: 260 } },
            bounds: { x: 24, y: 32, width: 120, height: 80 }
        })).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets[0]).toMatchObject({
            channels: [{
                label: "Speed",
                signal_name: "vehicle_speed",
                source_unit: "kph",
                unit: "kph",
                scale: { minimum: 0, maximum: 260, decimals: 0, dirty_epsilon: 25 }
            }],
            bounds: { x: 24, y: 32, width: 120, height: 80 }
        });
        expect(session.update_widget("editable", { channel: { warn_hi: 200 } })).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets[0]!.channels[0]!.warn_hi).toBe(200);
        expect(session.update_widget("editable", { channel: { warn_hi: null } })).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets[0]!.channels[0]!.warn_hi).toBeNull();
        expect(session.update_widget("editable", { channel_index: 1, channel: { label: "X" } })).toEqual({
            changed: false,
            reason: "channel_not_found"
        });
        expect(session.update_widget("editable", { flags: { show_peak: true }, variant: 0 })).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets[0]!.flags).toStrictEqual({
            show_value: true, show_label: true, show_peak: true, show_level_bar: false
        });

        expect(session.update_widget("editable", { bounds: { x: 460 } })).toEqual({
            changed: false,
            reason: "bounds_invalid"
        });
        expect(session.undo()).toEqual({ changed: true });
        expect(session.undo()).toEqual({ changed: true });
        expect(session.undo()).toEqual({ changed: true });
        expect(session.undo()).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets[0]!.channels[0]!.label).toBe("EDITABLE");
    });

    it("moves a multi-selection to the front without changing its internal layer order", () => {
        const session = new EditorSession(document_with([
            widget("one", 0, 0),
            widget("two", 110, 0),
            widget("three", 220, 0)
        ]));
        session.select_widgets(["one", "two"]);

        expect(session.reorder_selection("front")).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets.map((item) => item.id)).toEqual([
            "three",
            "one",
            "two"
        ]);
        expect(session.reorder_selection("front")).toEqual({ changed: false, reason: "no_change" });
    });

    it("renames the document without discarding selection or undo history", () => {
        const session = new EditorSession(document_with([widget("selected", 0, 0)]));
        session.select_widgets(["selected"]);

        expect(session.rename_document("Track layout")).toEqual({ changed: true });
        expect(session.state().document.name).toBe("Track layout");
        expect(session.state().selected_widget_ids).toEqual(["selected"]);
        expect(session.undo()).toEqual({ changed: true });
        expect(session.state().document.name).toBe("Editor test");
    });

    it("aligns and distributes selected widgets while preserving authored layer order", () => {
        const session = new EditorSession(document_with([
            widget("one", 10, 20, 40, 40),
            widget("two", 90, 60, 40, 40),
            widget("three", 210, 100, 40, 40)
        ]));
        session.select_widgets(["one", "two", "three"]);

        expect(session.align_selection("top")).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets.map((item) => item.bounds.y)).toEqual([20, 20, 20]);
        expect(session.distribute_selection("horizontal")).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets.map((item) => item.bounds.x)).toEqual([10, 110, 210]);
        expect(session.state().document.views[0]!.widgets.map((item) => item.id)).toEqual(["one", "two", "three"]);
    });

    it("updates a shared style palette as one undoable edit", () => {
        const session = new EditorSession(document_with([widget("styled", 0, 0)]));

        expect(session.update_style(DEFAULT_GAUGE_STYLE_ID, { colors: { accent_rgb: 0x123456, track_rgb: 0x010203 } })).toEqual({
            changed: true
        });
        const style = session.state().document.styles.find((candidate) => candidate.id === DEFAULT_GAUGE_STYLE_ID)!;
        expect([style.colors.accent_rgb, style.colors.track_rgb]).toStrictEqual([0x123456, 0x010203]);
        expect(session.update_style(DEFAULT_GAUGE_STYLE_ID, { colors: { accent2_rgb: -1 } })).toEqual({
            changed: false,
            reason: "color_invalid"
        });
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

    it("selects another authored view and clears widget selection", () => {
        const base = document_with([widget("first", 0, 0)]);
        const session = new EditorSession({
            ...base,
            views: [
                base.views[0]!,
                { id: "view-2", name: "Second", widgets: [widget("second", 20, 20)] }
            ]
        });
        session.select_widgets(["first"]);

        expect(session.select_view("view-2")).toEqual({ changed: true });
        expect(session.state()).toMatchObject({
            selected_view_id: "view-2",
            selected_widget_ids: []
        });
        expect(session.select_view("missing")).toEqual({ changed: false, reason: "view_not_found" });
    });

    it("covers every alignment mode", () => {
        const expected: Readonly<Record<string, readonly number[]>> = {
            left: [10, 10],
            right: [70, 90],
            horizontal_center: [40, 50],
            top: [20, 20],
            bottom: [80, 60],
            vertical_center: [50, 40]
        };

        Object.entries(expected).forEach(([alignment, coordinates]) => {
            const session = new EditorSession(document_with([
                widget("one", 10, 20, 40, 30),
                widget("two", 90, 60, 20, 50)
            ]));
            session.select_widgets(["one", "two"]);
            expect(session.align_selection(alignment as Parameters<EditorSession["align_selection"]>[0]))
                .toEqual({ changed: true });
            const bounds = session.state().document.views[0]!.widgets.map((item) => item.bounds);
            const actual = alignment === "left" || alignment === "right" || alignment === "horizontal_center"
                ? bounds.map((item) => item.x)
                : bounds.map((item) => item.y);
            expect(actual).toEqual(coordinates);
        });
    });

    it("distributes vertically, sends layers backward, and moves without grid snap", () => {
        const session = new EditorSession(document_with([
            widget("one", 10, 10, 40, 40),
            widget("two", 60, 80, 40, 40),
            widget("three", 110, 210, 40, 40)
        ]));
        session.select_widgets(["one", "two", "three"]);
        expect(session.distribute_selection("vertical")).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets.map((item) => item.bounds.y))
            .toEqual([10, 110, 210]);

        session.select_widgets(["two", "three"]);
        expect(session.reorder_selection("back")).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets.map((item) => item.id))
            .toEqual(["two", "three", "one"]);
        expect(session.move_selection(3, 4, false)).toEqual({ changed: true });
        expect(session.state().document.views[0]!.widgets.slice(0, 2).map((item) => item.bounds))
            .toEqual([
                { x: 63, y: 114, width: 40, height: 40 },
                { x: 113, y: 214, width: 40, height: 40 }
            ]);
    });

    it("drops undo snapshots beyond the configured history limit", () => {
        const session = new EditorSession(document_with([]), { history_limit: 2 });
        expect(session.rename_document("B")).toEqual({ changed: true });
        expect(session.rename_document("C")).toEqual({ changed: true });
        expect(session.rename_document("D")).toEqual({ changed: true });

        expect(session.undo()).toEqual({ changed: true });
        expect(session.state().document.name).toBe("C");
        expect(session.undo()).toEqual({ changed: true });
        expect(session.state().document.name).toBe("B");
        expect(session.undo()).toEqual({ changed: false, reason: "nothing_to_undo" });
    });
});
