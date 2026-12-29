import { describe, expect, it } from "vitest";

import type { PreviewMode } from "../designer/preview_state";
import { GAUGE_STYLES, type KindName, type Part } from "./gauge_styles_generated";
import { palette_of_tables, tables_of } from "./geometry";
import { draw_rank, paint, paint_overlays, xy_bin_of } from "./painter";
import type { ArcPrim, LinePrim, Prim, TextPrim } from "./prims";
import { SAMPLE_ENVELOPE, strip_series, type ChannelLive, type ChannelSpec, type WidgetScene } from "./scene";

const BOOST: ChannelSpec = { label: "BOOST", unit_text: "bar", minimum: -1, maximum: 2, decimals: 2, warn_lo: null, warn_hi: 1.8, target: null, origin: 0 };
const AFR: ChannelSpec = { label: "AFR", unit_text: "AFR", minimum: 10, maximum: 18, decimals: 1, warn_lo: null, warn_hi: 16, target: 11.5, origin: 14.7 };
const ACC: ChannelSpec = { label: "G", unit_text: "g", minimum: -1.5, maximum: 1.5, decimals: 2, warn_lo: null, warn_hi: null, target: null, origin: null };
const RPM: ChannelSpec = { label: "RPM", unit_text: "rpm", minimum: 2000, maximum: 7000, decimals: 0, warn_lo: null, warn_hi: null, target: null, origin: null };
const MIL: ChannelSpec = { label: "MIL", unit_text: "", minimum: 0, maximum: 1, decimals: 0, warn_lo: null, warn_hi: null, target: null, origin: null };

const CHANNELS: Readonly<Record<KindName, readonly ChannelSpec[]>> = {
    dial: [BOOST], number: [BOOST], bar: [AFR], lamp: [MIL], dual: [BOOST, AFR], columns: [BOOST, BOOST, BOOST, BOOST],
    gforce: [ACC, ACC], strip: [BOOST], xy: [RPM, BOOST]
};

/** The value each kind shows in the `value` state, per channel. */
const VALUES: Readonly<Record<KindName, readonly number[]>> = {
    dial: [0.85], number: [0.85], bar: [12.4], lamp: [1], dual: [0.85, 12.4], columns: [0.4, 0.5, 0.9, 0.3],
    gforce: [0.8, 0.4], strip: [0.85], xy: [4050, 0.9]
};

interface SceneOptions {
    state?: PreviewMode;
    values?: readonly number[];
    warning?: boolean;
    beyond?: ChannelLive["beyond"];
    bounds?: [number, number, number, number];
    palette?: number;
    variant?: number;
}

const scene_of = (style_id: string, kind: KindName, options: SceneOptions = {}): WidgetScene => {
    const tables = tables_of(style_id)!;
    const state = options.state ?? "value";
    const values = options.values ?? VALUES[kind];
    const spec = CHANNELS[kind];
    const live: ChannelLive[] = spec.map((channel, index) => ({
        state,
        value: state === "value" ? values[index] ?? null : null,
        peak: kind === "dial" || kind === "number" ? 1.68 : null,
        warning: options.warning ?? false,
        beyond: options.beyond ?? "inside"
    }));
    const [x, y, w, h] = options.bounds ?? [0, 0, 466, 466];
    const records = state === "value" || state === "no_data";
    return {
        kind, x, y, w, h,
        variant: options.variant ?? 0,
        flags: { show_value: true, show_label: true, show_peak: true, show_level_bar: false },
        tables,
        palette: palette_of_tables(tables, tables.palettes[options.palette ?? 0]!),
        spec,
        live,
        state,
        band_on: true,
        strip: kind === "strip" && records ? strip_series(60, 0.6, 0.9).map((f) => -1 + 3 * f) : [],
        trail: kind === "gforce" && state === "value" ? [{ x: 0.1, y: 0.1 }, { x: 0.5, y: 0.3 }, { x: 0.8, y: 0.4 }] : [],
        envelope: kind === "gforce" && records ? SAMPLE_ENVELOPE : null,
        trace: kind === "xy" && state === "value" ? Array.from({ length: 51 }, (_, bin) => bin <= 20 ? 0.2 + bin * 0.03 : null) : null,
        reference: kind === "xy" ? [{ x: 2000, y: -0.4 }, { x: 4500, y: 1.2 }, { x: 7000, y: 1.4 }] : []
    };
};

const parts_of = (prims: readonly Prim[]): Part[] => prims.map((prim) => prim.part);
const of_part = (prims: readonly Prim[], part: Part): Prim[] => prims.filter((prim) => prim.part === part);
const texts = (prims: readonly Prim[]): TextPrim[] => prims.filter((prim): prim is TextPrim => prim.type === "text");

const KINDS: readonly KindName[] = ["dial", "number", "bar", "lamp", "dual", "columns", "gforce", "strip", "xy"];
const STATES: readonly PreviewMode[] = ["value", "no_data", "unavailable", "blocked"];

describe("every style draws every kind in every state from its tables", () => {
    it("paints only parts the kind's draw order lists, and in that order", () => {
        for (const tables of GAUGE_STYLES) {
            for (const kind of KINDS) {
                for (const state of STATES) {
                    for (const warning of [false, true]) {
                        const prims = paint(scene_of(tables.style_id, kind, { state, warning: warning && state === "value", beyond: warning ? "above" : "inside" }));
                        const order = tables.kinds[kind];
                        const ranks = prims.map((prim) => draw_rank(order, prim.part));
                        for (const [index, prim] of prims.entries()) {
                            expect(ranks[index], `${tables.style_id} ${kind} ${state}: '${prim.part}' is not in the draw order`).toBeLessThan(Number.MAX_SAFE_INTEGER);
                        }
                        expect([...ranks].sort((a, b) => a - b)).toStrictEqual(ranks);
                    }
                }
            }
        }
    });

    it("draws in each palette's own colours: every primitive's colour is a role or a listed blend", () => {
        for (const tables of GAUGE_STYLES) {
            tables.palettes.forEach((palette, index) => {
                const allowed = new Set([...Object.values(palette.roles).map((color) => color.hex), ...Object.values(palette.blends).map((color) => color.hex)]);
                for (const kind of KINDS) {
                    for (const prim of paint(scene_of(tables.style_id, kind, { palette: index, warning: true }))) {
                        expect(allowed.has(prim.color), `${tables.style_id} ${palette.palette_id} ${kind} ${prim.part} ${prim.color}`).toBe(true);
                    }
                }
            });
        }
    });
});

describe("radial kinds", () => {
    it("centre the ring in the bounds, on S = min(width, height)", () => {
        // A dial in a wide box: its ring is centred, and sized by the height.
        const prims = paint(scene_of("rounded_ring", "dial", { bounds: [40, 100, 380, 220] }));
        const track = of_part(prims, "track")[0] as ArcPrim;
        expect(track.cx).toBe(230);
        expect(track.cy).toBe(210);
        const g = tables_of("rounded_ring")!.kinds.dial.geometry;
        expect(track.r).toBeCloseTo(220 / 2 - g.inset_ratio! * 220 - g.track_width_ratio! * 220 / 2);
        // And in a tall box.
        const tall = of_part(paint(scene_of("rounded_ring", "dual", { bounds: [0, 0, 200, 400] })), "outer_track")[0] as ArcPrim;
        expect([tall.cx, tall.cy]).toStrictEqual([100, 200]);
        const gforce = of_part(paint(scene_of("rounded_ring", "gforce", { bounds: [100, 0, 300, 466] })), "ring")[0] as ArcPrim;
        expect(gforce.cx).toBe(250);
        expect(gforce.cy).toBeCloseTo(83 + 0.448 * 300);
    });
});

describe("states", () => {
    it("value: the indicator from the origin to the value, the value text in foreground", () => {
        const prims = paint(scene_of("rounded_ring", "dial"));
        const indicator = of_part(prims, "indicator")[0] as ArcPrim;
        // Origin 0 on -1..2 is a third of the 270 degree sweep from 135.
        expect(indicator.a0).toBeCloseTo(225);
        expect(indicator.a1).toBeCloseTo(135 + 270 * 1.85 / 3);
        expect(texts(prims).find((text) => text.part === "value")).toMatchObject({ text: "0.85", color: "#FFFFFF", face: "value", size: 140 });
        expect(of_part(prims, "zero_mark")).toHaveLength(1);
        expect(of_part(prims, "edge_band")).toHaveLength(0);
    });

    it("warning: the indicator and value text in warning, and the edge band lit", () => {
        const prims = paint(scene_of("rounded_ring", "dial", { values: [1.92], warning: true }));
        expect(of_part(prims, "indicator")[0]!.color).toBe("#FFD60A");
        expect(texts(prims).find((text) => text.part === "value")!.color).toBe("#FFD60A");
        expect(of_part(prims, "edge_band")).toHaveLength(1);
    });

    it("over range: the indicator stops at the end and a chevron sits past it; the text shows the true number", () => {
        const prims = paint(scene_of("rounded_ring", "dial", { values: [2.35], warning: true, beyond: "above" }));
        expect((of_part(prims, "indicator")[0] as ArcPrim).a1).toBeCloseTo(405);
        expect(of_part(prims, "over_range_chevron")).toHaveLength(1);
        expect(texts(prims).find((text) => text.part === "value")!.text).toBe("2.35");
    });

    it("no data: no indicator, --- in muted; the track, label and peak marker stay", () => {
        const prims = paint(scene_of("rounded_ring", "dial", { state: "no_data" }));
        expect(of_part(prims, "indicator")).toHaveLength(0);
        expect(texts(prims).find((text) => text.part === "value")).toMatchObject({ text: "---", color: "#A0A0A6" });
        expect(parts_of(prims)).toEqual(expect.arrayContaining(["track", "label", "peak_marker"]));
    });

    it("unavailable: one diagonal in muted and the label; no track, indicator or value", () => {
        const prims = paint(scene_of("rounded_ring", "dial", { state: "unavailable" }));
        expect(parts_of(prims)).toStrictEqual(["label", "unavailable_mark"]);
        expect(of_part(prims, "unavailable_mark")[0]!.color).toBe("#A0A0A6");
    });

    it("blocked: only the track and static chrome, no text", () => {
        for (const kind of KINDS) {
            for (const tables of GAUGE_STYLES) {
                // needle_dial's numerals are its printed scale: static chrome, drawn in every state.
                const text = texts(paint(scene_of(tables.style_id, kind, { state: "blocked" }))).filter((prim) => prim.part !== "tick_labels");
                expect(text, `${tables.style_id} ${kind}`).toHaveLength(0);
            }
        }
        expect(parts_of(paint(scene_of("rounded_ring", "dial", { state: "blocked" })))).toStrictEqual(["track", "warning_band_hi"]);
    });

    it("each kind's four states draw differently", () => {
        for (const tables of GAUGE_STYLES) {
            for (const kind of KINDS) {
                const drawn = STATES.map((state) => JSON.stringify(paint(scene_of(tables.style_id, kind, { state }))));
                expect(new Set(drawn).size, `${tables.style_id} ${kind}`).toBe(STATES.length);
            }
        }
    });

    it("a single-hue palette draws a warning value inverted, on a foreground box", () => {
        const led = tables_of("led_segments")!;
        const lcd = led.palettes.findIndex((palette) => palette.single_hue);
        const prims = paint(scene_of("led_segments", "number", { palette: lcd, warning: true, values: [1.9] }));
        const box = prims.find((prim) => prim.part === "value" && prim.type === "rect");
        const roles = led.palettes[lcd]!.roles;
        expect(box?.color).toBe(roles.foreground.hex);
        expect(texts(prims).find((text) => text.part === "value")!.color).toBe(roles.background.hex);
    });

    it("dual and columns hold a state per channel", () => {
        const scene = scene_of("rounded_ring", "columns");
        const mixed: WidgetScene = { ...scene, live: scene.live.map((live, index) => index === 2 ? { ...live, state: "unavailable", value: null } : live) };
        const prims = paint(mixed);
        expect(of_part(prims, "col_unavailable_mark")).toHaveLength(1);
        expect(of_part(prims, "col_track")).toHaveLength(3);
        const dual = scene_of("rounded_ring", "dual");
        const inner_missing = paint({ ...dual, live: [dual.live[0]!, { ...dual.live[1]!, state: "no_data", value: null }] });
        expect(of_part(inner_missing, "inner_indicator")).toHaveLength(0);
        expect(texts(inner_missing).find((text) => text.part === "inner_value")!.text).toBe("---");
    });

    it("gforce and xy keep their records in no data and drop the readings", () => {
        const gforce = paint(scene_of("rounded_ring", "gforce", { state: "no_data" }));
        expect(of_part(gforce, "peak_envelope")).toHaveLength(1);
        expect(of_part(gforce, "dot")).toHaveLength(0);
        expect(of_part(gforce, "trail")).toHaveLength(0);
        const xy = paint(scene_of("rounded_ring", "xy", { state: "no_data" }));
        expect(of_part(xy, "reference_run")).toHaveLength(1);
        expect(of_part(xy, "live_trace")).toHaveLength(0);
        const strip = paint(scene_of("rounded_ring", "strip", { state: "no_data" }));
        expect(of_part(strip, "plot_line").length).toBeGreaterThan(0);
        expect(of_part(strip, "end_dot")).toHaveLength(0);
    });

    it("puts the current xy point in its own bin", () => {
        expect(xy_bin_of(RPM, 2000)).toBe(0);
        expect(xy_bin_of(RPM, 4050)).toBe(21);
        expect(xy_bin_of(RPM, 7001)).toBe(51);
    });
});

describe("indicator modes", () => {
    it("draws led_segments' arcs as segments with a 4 px gap, and tick_scale's as 5 px ticks at a 10 px pitch", () => {
        const led = of_part(paint(scene_of("led_segments", "dial")), "track")[0] as ArcPrim;
        expect(led.cap).toBe("butt");
        expect(led.dash?.off).toBe(4);
        const ticks = of_part(paint(scene_of("tick_scale", "dial")), "track")[0] as ArcPrim;
        expect(ticks.dash?.on).toBe(5);
        // 97 ticks over the full face's 270 degrees.
        expect(ticks.r * (ticks.a1 - ticks.a0) * Math.PI / 180 / (ticks.dash!.on + ticks.dash!.off)).toBeCloseTo(97, 6);
    });

    it("draws needle_dial's numerals in the palette's value face at a numeral step (D-106)", () => {
        const tables = tables_of("needle_dial")!;
        expect(tables.type.numeral_px).toStrictEqual([40, 32, 24, 18]);
        // About 40 px at full size, times the face's value_scale (white_face_tuner's Russo One is 0.8).
        const sizes = tables.palettes.map((_, palette) =>
            texts(of_part(paint(scene_of("needle_dial", "dial", { palette })), "tick_labels")).map((prim) => [prim.face, prim.size]));
        expect(sizes.map((numerals) => numerals[0])).toStrictEqual([["value", 40], ["value", 40], ["value", 40], ["value", 32]]);
        expect(sizes.every((numerals) => numerals.length === 4)).toBe(true);
        // A 220 px dial takes the smallest step.
        const small = texts(of_part(paint(scene_of("needle_dial", "dial", { bounds: [0, 0, 220, 220] })), "tick_labels"));
        expect(small.map((prim) => prim.size)).toStrictEqual([18, 18, 18, 18]);
        // Every glyph a numeral uses is in the value subsets.
        for (const prim of texts(of_part(paint(scene_of("needle_dial", "dial")), "tick_labels"))) {
            expect([...prim.text].every((ch) => tables.type.value_glyphs.includes(ch)), prim.text).toBe(true);
        }
        // The other styles have no numerals and no numeral steps.
        expect(GAUGE_STYLES.filter((style) => style.type.numeral_px.length > 0).map((style) => style.style_id)).toStrictEqual(["needle_dial"]);
    });

    it("draws needle_dial's ticks 4 and 8 px wide", () => {
        const prims = paint(scene_of("needle_dial", "dial"));
        expect((of_part(prims, "ticks_minor")[0] as LinePrim).w).toBe(4);
        expect((of_part(prims, "ticks_major")[0] as LinePrim).w).toBe(8);
    });

    it("draws needle_dial with a printed scale, a tapered needle and a hub that stays when blocked", () => {
        const prims = paint(scene_of("needle_dial", "dial"));
        expect(of_part(prims, "needle")[0]?.type).toBe("polygon");
        expect(of_part(prims, "ticks_major")).toHaveLength(7);
        expect(of_part(prims, "tick_labels")).toHaveLength(4);
        expect(parts_of(paint(scene_of("needle_dial", "dial", { state: "blocked" })))).toEqual(expect.arrayContaining(["hub", "hub_dot"]));
        expect(of_part(paint(scene_of("needle_dial", "dial", { state: "no_data" })), "needle")).toHaveLength(0);
    });

    it("draws glow_arc's two glow layers under the track, in their listed blends", () => {
        const tables = tables_of("glow_arc")!;
        const prims = paint(scene_of("glow_arc", "dial"));
        expect(parts_of(prims).slice(0, 3)).toStrictEqual(["glow_outer", "glow_inner", "track"]);
        expect(of_part(prims, "glow_outer")[0]!.color).toBe(tables.palettes[0]!.blends.glow_outer_accent!.hex);
    });

    it("draws square ends on flat_block and round ones on rounded_ring", () => {
        expect((of_part(paint(scene_of("flat_block", "dial")), "indicator")[0] as ArcPrim).cap).toBe("butt");
        expect((of_part(paint(scene_of("rounded_ring", "dial")), "indicator")[0] as ArcPrim).cap).toBe("round");
    });

    it("plots a strip as each style says: fill, line, steps or bars", () => {
        expect(of_part(paint(scene_of("rounded_ring", "strip")), "plot_fill").length).toBeGreaterThan(0);
        expect(of_part(paint(scene_of("needle_dial", "strip")), "plot_fill")).toHaveLength(0);
        expect(of_part(paint(scene_of("led_segments", "strip")), "plot_bars").length).toBe(20);
        const steps = of_part(paint(scene_of("flat_block", "strip")), "plot_line")[0]!;
        expect(steps.type === "path" && steps.points.length).toBeGreaterThan(30);
    });

    it("draws fine_line's bars thin with a pointer", () => {
        expect(of_part(paint(scene_of("fine_line", "bar")), "pointer")).toHaveLength(1);
        expect(of_part(paint(scene_of("rounded_ring", "bar")), "pointer")).toHaveLength(0);
    });
});

describe("size steps", () => {
    it("drops the label, unit and peak marker as a dial shrinks", () => {
        const at = (size: number): Part[] => parts_of(paint(scene_of("rounded_ring", "dial", { bounds: [0, 0, size, size] })));
        expect(at(466)).toEqual(expect.arrayContaining(["label", "unit", "secondary", "peak_marker"]));
        expect(at(300)).toEqual(expect.arrayContaining(["label", "peak_marker"]));
        expect(at(300)).not.toContain("unit");
        expect(at(150)).not.toContain("label");
        expect(at(150)).toContain("value");
    });
});

describe("overlays", () => {
    it("draws the badge at (233, 439) and the notice above it, in the palette's roles", () => {
        const tables = tables_of("rounded_ring")!;
        const prims = paint_overlays(tables, palette_of_tables(tables, tables.palettes[0]!), { badge: true, notice: true });
        expect(prims[0]).toMatchObject({ type: "text", text: "BUILT-IN", color: "#A0A0A6" });
        expect(prims[1]).toMatchObject({ type: "disc", cx: 233, cy: 439, r: 16, color: "#FFD60A" });
        expect(prims[2]).toMatchObject({ type: "text", text: "!", color: "#000000" });
        expect(paint_overlays(tables, palette_of_tables(tables, tables.palettes[0]!), { badge: false, notice: false })).toHaveLength(0);
    });
});
