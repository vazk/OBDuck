import { describe, expect, it } from "vitest";

import type { DisplayView, GaugeInstance } from "../domain/model";
import {
    DEFAULT_PREVIEW_CONTROL,
    preview_value_of,
    select_strip_state,
    slide_to,
    STRIP_STATES,
    strip_frames,
    strip_state_of,
    view_preview,
    widget_preview
} from "./preview_state";
import { custom_of, gauge_of, record_of } from "./test_support";

const STYLE = record_of("rounded_ring");
const [BOOST] = gauge_of("boost_centre_zero", STYLE);
const view_of = (widgets: readonly GaugeInstance[]): DisplayView => ({ id: "view-1", name: "Main", widgets: [...widgets] });
const at = (position: number) => ({ ...DEFAULT_PREVIEW_CONTROL, value: { kind: "position" as const, position } });

describe("the state control", () => {
    it("moves a value over the scale and past both ends: normal, warning and over-range", () => {
        // boost in bar: -1 to 2, warn_hi 1.8, two decimals.
        const mid = view_preview(view_of([BOOST!]), at(0.5), [], () => 0).widgets[0]!;
        expect(mid).toMatchObject({ state: "value", warning: false, controlled: true });
        expect(mid.channels[0]).toStrictEqual({ state: "value", value: 0.5, warning: false, over_range: null, text: "0.50" });
        const warn = view_preview(view_of([BOOST!]), at(0.95), [], () => 0).widgets[0]!;
        expect(warn.warning).toBe(true);
        expect(warn.channels[0]).toMatchObject({ warning: true, over_range: null });
        const over = view_preview(view_of([BOOST!]), at(1.1), [], () => 0).widgets[0]!.channels[0]!;
        expect(over).toMatchObject({ warning: true, over_range: "maximum" });
        expect(over.value).toBeCloseTo(2.3);
        expect(view_preview(view_of([BOOST!]), at(-0.1), [], () => 0).widgets[0]!.channels[0]!.over_range).toBe("minimum");
    });

    it("shows no data as ---, and unavailable and blocked with no text", () => {
        for (const [mode, text] of [["no_data", "---"], ["unavailable", ""], ["blocked", ""]] as const) {
            const preview = view_preview(view_of([BOOST!]), { ...DEFAULT_PREVIEW_CONTROL, mode }, [], () => 0).widgets[0]!;
            expect(preview.state).toBe(mode);
            expect(preview.channels[0]).toStrictEqual({ state: mode, value: null, warning: false, over_range: null, text });
        }
    });

    it("applies to the selected widgets, and the rest show the baseline reading", () => {
        const lamp = { ...custom_of("lamp", STYLE), id: "lamp-9" };
        const preview = view_preview(view_of([BOOST!, lamp]), { ...DEFAULT_PREVIEW_CONTROL, mode: "no_data" }, [lamp.id], () => 1);
        expect(preview.widgets.map((widget) => [widget.state, widget.controlled])).toStrictEqual([["value", false], ["no_data", true]]);
        expect(preview.widgets[0]!.channels[0]!.text).toBe("1.00");
    });

    it("carries the badge and the built-in notice toggles", () => {
        const preview = view_preview(view_of([BOOST!]), { ...DEFAULT_PREVIEW_CONTROL, degraded_badge: true, built_in_notice: true }, [], () => 0);
        expect(preview).toMatchObject({ degraded_badge: true, built_in_notice: true });
    });

    it("lights a lamp in the upper half of the slider, and never warns on it", () => {
        const lamp = custom_of("lamp", STYLE);
        expect(view_preview(view_of([lamp]), at(0.8), [], () => 0).widgets[0]!.channels[0]).toMatchObject({ value: 1, text: "ON", warning: false });
        expect(view_preview(view_of([lamp]), at(0.2), [], () => 0).widgets[0]!.channels[0]).toMatchObject({ value: 0, text: "OFF" });
    });

    it("judges every column by channel 0's thresholds, and xy's warning by its y channel", () => {
        const [columns] = gauge_of("column_set", STYLE);
        const warned = widget_preview(columns!, "value", () => 950, true);
        expect(warned.channels.map((channel) => channel.warning)).toStrictEqual([true, true, true, true]);
        const [xy] = gauge_of("xy_trace", STYLE);
        const thresholded = { ...xy!, channels: [{ ...xy!.channels[0]!, warn_hi: 3000 }, { ...xy!.channels[1]!, warn_hi: 1.5 }] };
        expect(widget_preview(thresholded, "value", (index) => index === 0 ? 6000 : 1, true).warning).toBe(false);
        expect(widget_preview(thresholded, "value", (index) => index === 0 ? 2500 : 1.9, true).warning).toBe(true);
    });

    it("sets every channel of a widget alike, and never warns on gforce", () => {
        const [gforce] = gauge_of("gforce_circle", STYLE);
        expect(widget_preview(gforce!, "value", () => 1.4, true)).toMatchObject({ state: "value", warning: false });
        const blocked = widget_preview(gforce!, "blocked", () => 0, true);
        expect(blocked.channels.map((channel) => channel.state)).toStrictEqual(["blocked", "blocked"]);
    });
});

describe("the strip before install", () => {
    it("shows the view in the six states, each value chosen to show its state", () => {
        expect(STRIP_STATES.map((state) => state.id)).toStrictEqual(["value_mid", "warning", "over_range", "no_data", "unavailable", "blocked"]);
        const frames = strip_frames(view_of([BOOST!]));
        expect(frames.map((frame) => frame.preview.widgets[0]!.state)).toStrictEqual(["value", "value", "value", "no_data", "unavailable", "blocked"]);
        expect(frames[1]!.preview.widgets[0]!.warning).toBe(true);
        expect(frames[2]!.preview.widgets[0]!.channels[0]!.over_range).toBe("maximum");
        expect(preview_value_of(BOOST!, 0, { kind: "warning" })).toBeCloseTo(1.9);
    });

    it("pushes a channel with only warn_lo below it, and shows one with no thresholds near the top", () => {
        const [oil] = gauge_of("sweep_arc", STYLE);
        expect(preview_value_of(oil!, 0, { kind: "warning" })).toBeCloseTo(0.5);
        const plain = { ...oil!, channels: [{ ...oil!.channels[0]!, warn_lo: null }] };
        expect(widget_preview(plain, "value", (index) => preview_value_of(plain, index, { kind: "warning" }), true).warning).toBe(false);
    });
});

describe("the strip as the state control", () => {
    it("draws the value frame at the slider's position", () => {
        const frames = strip_frames(view_of([BOOST!]), 0.95);
        expect(frames[0]!.preview.widgets[0]!.warning).toBe(true);
        expect(strip_frames(view_of([BOOST!]))[0]!.preview.widgets[0]!.channels[0]!.value).toBeCloseTo(0.5);
    });

    it("highlights the tile of the state shown, the slider's values all under Value", () => {
        expect(strip_state_of(DEFAULT_PREVIEW_CONTROL)).toBe("value_mid");
        expect(strip_state_of(at(1.1))).toBe("value_mid");
        for (const state of STRIP_STATES) {
            expect(strip_state_of(state.control)).toBe(state.id);
        }
    });

    it("selects a tile's state, keeping the toggles and the slider's position for Value", () => {
        const start = { ...at(0.8), degraded_badge: true, built_in_notice: true };
        const no_data = select_strip_state(start, "no_data");
        expect(no_data).toStrictEqual({ ...start, mode: "no_data" });
        const warning = select_strip_state(no_data, "warning");
        expect(warning).toStrictEqual({ ...start, mode: "value", value: { kind: "warning" } });
        expect(select_strip_state(warning, "value_mid")).toStrictEqual({ ...start, value: DEFAULT_PREVIEW_CONTROL.value });
        expect(select_strip_state(no_data, "value_mid")).toStrictEqual(start);
        expect(select_strip_state(warning, "blocked")).toStrictEqual({ ...start, mode: "blocked", value: DEFAULT_PREVIEW_CONTROL.value });
    });

    it("moves to the Value tile when the slider moves", () => {
        const moved = slide_to(select_strip_state({ ...DEFAULT_PREVIEW_CONTROL, degraded_badge: true }, "unavailable"), 0.3);
        expect(moved).toStrictEqual({ ...DEFAULT_PREVIEW_CONTROL, degraded_badge: true, value: { kind: "position", position: 0.3 } });
        expect(strip_state_of(moved)).toBe("value_mid");
    });
});
