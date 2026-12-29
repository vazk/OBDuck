import { readFileSync } from "node:fs";
import { resolve } from "node:path";

import { describe, expect, it } from "vitest";

import { GAUGE_STYLES } from "./gauge_styles_generated";
import {
    blend_hex,
    fraction,
    origin_of,
    palette_of_tables,
    pick_step,
    py_mod,
    radial_frame,
    rgb565_of,
    round_half_even,
    shown_parts,
    snap_angle,
    snap_fraction,
    step_deg,
    tables_of,
    value_scale_of
} from "./geometry";

describe("the generated style tables", () => {
    it("are schema/generated/gauge_styles.ts, byte for byte", () => {
        const source = readFileSync(resolve(process.cwd(), "..", "schema", "generated", "gauge_styles.ts"), "utf8");
        const copy = readFileSync(resolve(__dirname, "gauge_styles_generated.ts"), "utf8");
        expect(copy).toBe(source);
    });

    it("cover all seven styles", () => {
        expect(GAUGE_STYLES.map((tables) => tables.style_id)).toStrictEqual(
            ["rounded_ring", "needle_dial", "glow_arc", "flat_block", "led_segments", "tick_scale", "fine_line"]);
    });
});

describe("the radial frame", () => {
    it("takes S = min(width, height), centred in the bounds", () => {
        expect(radial_frame(0, 0, 466, 466)).toStrictEqual({ s: 466, cx: 233, cy: 233, top: 0, left: 0 });
        // A wide box: the square sits in the middle across, flush top and bottom.
        expect(radial_frame(10, 20, 400, 200)).toStrictEqual({ s: 200, cx: 210, cy: 120, top: 20, left: 110 });
        // A tall box: the square sits in the middle down.
        expect(radial_frame(100, 50, 220, 300)).toStrictEqual({ s: 220, cx: 210, cy: 200, top: 90, left: 100 });
    });
});

describe("scales", () => {
    it("holds a value's fraction at the ends, and a scale without span at 0", () => {
        expect(fraction(-1, 2, 0.5)).toBeCloseTo(0.5);
        expect(fraction(-1, 2, 5)).toBe(1);
        expect(fraction(-1, 2, -5)).toBe(0);
        expect(fraction(3, 3, 3)).toBe(0);
    });

    it("starts the fill at the origin, else 0 when the scale spans it, else the minimum", () => {
        expect(origin_of(10, 18, 14.7)).toBe(14.7);
        expect(origin_of(10, 18, 14.7, false)).toBe(10);
        expect(origin_of(-1, 2, null)).toBe(0);
        expect(origin_of(40, 130, null)).toBe(40);
    });
});

describe("font and size steps", () => {
    it("takes the largest step not above the target, the smallest when none fits", () => {
        expect(pick_step([140, 84, 44], 144.46)).toBe(140);
        expect(pick_step([140, 84, 44], 100)).toBe(84);
        expect(pick_step([140, 84, 44], 12)).toBe(44);
        expect(pick_step([34, 28, 24, 14], 28.9)).toBe(28);
    });

    it("shows a size step's parts by the bounds' smaller side or the height, and the last step below all", () => {
        const dial = tables_of("rounded_ring")!.kinds.dial.size_steps;
        expect([...shown_parts(dial, 466, 466)!]).toContain("secondary");
        expect([...shown_parts(dial, 466, 300)!]).toStrictEqual(["value", "label", "peak_marker"]);
        expect([...shown_parts(dial, 100, 100)!]).toStrictEqual(["value"]);
        const number = tables_of("rounded_ring")!.kinds.number.size_steps;
        expect(shown_parts(number, 120, 320)!.has("unit")).toBe(true);
        // Every style has the same steps, the ones gen.py draws by: a full-face fine_line dial
        // keeps its unit and peak line, and a full-face dual its labels.
        const thresholds = (tables: (typeof GAUGE_STYLES)[number]): number[][] =>
            Object.values(tables.kinds).map((kind) => kind.size_steps.map((step) => step.min_px));
        for (const tables of GAUGE_STYLES) {
            expect(thresholds(tables), tables.style_id).toStrictEqual(thresholds(tables_of("rounded_ring")!));
        }
        expect(shown_parts(tables_of("fine_line")!.kinds.dial.size_steps, 466, 466)!.has("secondary")).toBe(true);
        expect(shown_parts(tables_of("fine_line")!.kinds.dial.size_steps, 466, 466)!.has("unit")).toBe(true);
        expect(shown_parts(tables_of("fine_line")!.kinds.dual.size_steps, 466, 466)!.has("label")).toBe(true);
    });
});

describe("segments and ticks", () => {
    it("divide 270 degrees evenly, and the fill and needle modes have no step", () => {
        expect(step_deg(tables_of("led_segments")!)).toBe(5);
        expect(step_deg(tables_of("tick_scale")!)).toBe(2);
        expect(step_deg(tables_of("rounded_ring")!)).toBeNull();
        expect(step_deg(tables_of("needle_dial")!)).toBeNull();
    });

    it("snap an arc end to the nearest segment edge from the sweep start, as gen.py rounds", () => {
        const led = tables_of("led_segments")!;
        expect(snap_angle(led, 228, 135)).toBe(230);
        expect(snap_angle(led, 137.5, 135)).toBe(135);
        expect(snap_angle(tables_of("rounded_ring")!, 228.3, 135)).toBe(228.3);
        expect(round_half_even(2.5)).toBe(2);
        expect(round_half_even(3.5)).toBe(4);
        expect(round_half_even(-0.4)).toBe(-0);
    });

    it("snap a bar to whole blocks", () => {
        expect(snap_fraction(tables_of("led_segments")!, 0.55, "bar")).toBeCloseTo(14 / 26);
        expect(snap_fraction(tables_of("tick_scale")!, 0.5, "column")).toBe(0.5);
        expect(snap_fraction(tables_of("flat_block")!, 0.551, "bar")).toBe(0.551);
        expect(py_mod(-1, 5)).toBe(4);
    });
});

describe("palettes", () => {
    it("compute each listed blend by its rule, as style.json lists it", () => {
        for (const tables of GAUGE_STYLES) {
            for (const palette of tables.palettes) {
                const scene = palette_of_tables(tables, palette);
                for (const [name, color] of Object.entries(palette.blends)) {
                    expect(scene.blends[name as keyof typeof scene.blends], `${tables.style_id} ${palette.palette_id} ${name}`).toBe(color.hex);
                    expect(rgb565_of(color.hex)).toBe(color.rgb565);
                }
                expect(scene.single_hue).toBe(palette.single_hue);
            }
        }
    });

    it("blend channel by channel and round", () => {
        expect(blend_hex("#FFD60A", "#370411", 0.6)).toBe("#AF820D");
        expect(value_scale_of("orbitron_600")).toBe(0.72);
        expect(value_scale_of("unknown")).toBe(1);
    });
});
