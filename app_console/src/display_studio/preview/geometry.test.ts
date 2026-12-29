import { readFileSync } from "node:fs";
import { resolve } from "node:path";

import { describe, expect, it } from "vitest";

import { GAUGE_STYLES } from "./gauge_styles_generated";
import {
    arc_step,
    bar_count,
    blend_hex,
    count_along,
    fraction,
    nearest,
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
    // A full-face dial's ring centre: 466 / 2 - 0.0215 x 466 - 0.073 x 466 / 2.
    const R = 466 / 2 - 0.0215 * 466 - 0.073 * 466 / 2;

    it("are counted from the length at the style's pitch (D-106), and the fill and needle modes have none", () => {
        const ticks = tables_of("tick_scale")!;
        const led = tables_of("led_segments")!;
        // tick_scale: 97 ticks over a full-face dial's 270 degrees, 65 over the semicircle.
        expect(270 / arc_step(ticks, R, 270)!).toBeCloseTo(97, 9);
        expect(180 / arc_step(ticks, R, 180)!).toBeCloseTo(65, 9);
        // Half the size: the same tick and pitch, about half as many.
        expect(270 / arc_step(ticks, 466 / 4 - 0.0215 * 233 - 0.073 * 233 / 2, 270)!).toBeCloseTo(49, 9);
        // Along a bar or column, 5 px ticks with 3 px gaps: 24 on the 192 px vertical bar.
        expect(bar_count(ticks, 192)).toBe(24);
        expect(bar_count(ticks, 0.34 * 466)).toBe(20);
        // led_segments: 54 segments at about 18 px, 26 blocks on the 306 px bar at about 12 px.
        expect(270 / arc_step(led, R, 270)!).toBeCloseTo(54, 9);
        expect(bar_count(led, 306)).toBe(26);
        expect(bar_count(led, 0.34 * 466)).toBe(13);
        expect(arc_step(tables_of("rounded_ring")!, R, 270)).toBeNull();
        expect(arc_step(tables_of("needle_dial")!, R, 270)).toBeNull();
        expect(bar_count(tables_of("flat_block")!, 306)).toBeNull();
        // At least one, however short.
        expect(count_along(2, 10)).toBe(1);
    });

    it("round to the nearest, a tie or a hair below one going up, as gen.py and the firmware do", () => {
        expect(nearest(13.5)).toBe(14);
        expect(nearest(13.4995)).toBe(14);
        expect(nearest(13.498)).toBe(13);
        expect(nearest(25.5)).toBe(26);
        expect(nearest(16.2)).toBe(16);
    });

    it("snap an arc end to the nearest segment edge from the sweep start", () => {
        const step = arc_step(tables_of("led_segments")!, R, 270)!;
        expect(step).toBeCloseTo(5, 9);
        expect(snap_angle(228, 135, 5)).toBe(230);
        expect(snap_angle(137.5, 135, 5)).toBe(140);
        expect(snap_angle(228.3, 135, null)).toBe(228.3);
        // 12.4 on a 10 to 18 scale, over dual's inner ring of 45 segments: a tie, which goes up.
        expect(snap_angle(135 + (12.4 - 10) / 8 * 270, 135, 6)).toBe(135 + 14 * 6);
        expect(round_half_even(2.5)).toBe(2);
        expect(round_half_even(3.5)).toBe(4);
        expect(round_half_even(-0.4)).toBe(-0);
    });

    it("snap a bar to whole blocks of its own length", () => {
        expect(snap_fraction(tables_of("led_segments")!, 0.55, 306)).toBeCloseTo(14 / 26);
        expect(snap_fraction(tables_of("tick_scale")!, 0.5, 192)).toBe(0.5);
        expect(snap_fraction(tables_of("flat_block")!, 0.551, 306)).toBe(0.551);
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
