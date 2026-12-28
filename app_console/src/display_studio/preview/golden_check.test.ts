import { describe, expect, it } from "vitest";

import { classes_of, compare_images, dilate, image_from_bitmap, parse_cases, scene_from_case, to565, type Image565 } from "./golden_check";
import { tables_of } from "./geometry";

const CASES = `style rounded_ring
case gforce-value-mid.png
kind GFORCE
bounds 0 0 466 466
palette 0
variant 0
flags 5
channel 0 label=G unit=13 min=-1.5 max=1.5 decimals=2
channel 1 label=G unit=13 min=-1.5 max=1.5 decimals=2
live 0 VALUE 0.82 nan 0 0
live 1 VALUE 0.37 nan 0 0
widget_state VALUE
envelope 0.65 0.8 1.1 1.25 1.3 1.2 1.15 1.2 1.3 1.25 1.05 0.8
trail 0.0 0.05 0.02 0.3
end
case dial-over-range.png
kind DIAL
bounds 0 0 466 466
palette 1
variant 0
flags 7
channel 0 label=BOOST unit=1 min=-1.0 max=2.0 decimals=2 warn_hi=1.8 origin=0.0
live 0 VALUE 2.35 2.35 1 2
widget_state VALUE
end
`;

describe("the golden cases", () => {
    it("reads tools/gauge_render_cases.py's file", () => {
        const cases = parse_cases(CASES);
        expect(cases.map((c) => c.name)).toStrictEqual(["gforce-value-mid.png", "dial-over-range.png"]);
        const [gforce, dial] = cases;
        expect(gforce).toMatchObject({ kind: "gforce", flags: 5, widget_state: "value", trail: [0, 0.05, 0.02, 0.3] });
        expect(gforce!.channels[0]!.spec.unit_text).toBe("g");
        expect(dial!.palette).toBe(1);
        expect(dial!.channels[0]!.spec).toMatchObject({ warn_hi: 1.8, origin: 0, warn_lo: null, target: null });
        expect(dial!.channels[0]!.live).toStrictEqual({ state: "value", value: 2.35, peak: 2.35, warning: true, beyond: "above" });
    });

    it("offers a gforce's trail and reading to its envelope, as the firmware's history does", () => {
        const [gforce] = parse_cases(CASES);
        const { scene } = scene_from_case(gforce!, tables_of("rounded_ring")!);
        expect(scene.trail).toStrictEqual([{ x: 0, y: 0.05 }, { x: 0.02, y: 0.3 }, { x: 0.82, y: 0.37 }]);
        expect(scene.envelope).toHaveLength(12);
        expect(scene.flags).toStrictEqual({ show_value: true, show_label: false, show_peak: true, show_level_bar: false });
    });
});

const image = (width: number, height: number, fill: number): Image565 =>
    ({ width, height, px: new Uint16Array(width * height).fill(fill), outside: new Uint8Array(width * height) });

describe("the comparison", () => {
    it("dilates a mask by 2 px in a square", () => {
        const mask = new Uint8Array(49);
        mask[24] = 1;
        const out = dilate(mask, 7, 7);
        expect(out.reduce((sum, v) => sum + v, 0)).toBe(25);
        expect(out[0]).toBe(0);
        expect(out[8]).toBe(1);
    });

    it("passes a part within 2 px and fails one drawn farther away", () => {
        const classes = [{ name: "accent", rgb565: 0xf889 }];
        const golden = image(64, 64, 0);
        const near = image(64, 64, 0);
        const far = image(64, 64, 0);
        for (let y = 20; y < 44; y++) {
            for (let x = 20; x < 44; x++) {
                golden.px[y * 64 + x] = 0xf889;
                near.px[y * 64 + x + 2] = 0xf889;
                far.px[y * 64 + x + 12] = 0xf889;
            }
        }
        expect(compare_images(golden, near, classes).pass).toBe(true);
        const result = compare_images(golden, far, classes);
        expect(result.pass).toBe(false);
        expect(result.classes[0]).toMatchObject({ golden: 576, rendered: 576 });
        expect(result.classes[0]!.missing).toBeGreaterThan(80);
    });

    it("ignores what lies outside the panel", () => {
        const golden = image(64, 64, 0);
        golden.outside.fill(1);
        const rendered = image(64, 64, 0xffff);
        expect(compare_images(golden, rendered, [{ name: "foreground", rgb565: 0xffff }]).pass).toBe(true);
    });

    it("compares the roles but the background, and the listed blends, once per colour", () => {
        const tables = tables_of("rounded_ring")!;
        const { palette } = scene_from_case(parse_cases(CASES)[0]!, tables);
        const names = classes_of(palette).map((entry) => entry.name);
        expect(names).toStrictEqual(["foreground", "accent", "muted", "warning", "track", "accent2", "plot_fill", "warning_band"]);
        // ice's accent2 is its foreground: one class.
        const ice = scene_from_case({ ...parse_cases(CASES)[0]!, palette: 3 }, tables).palette;
        expect(classes_of(ice).map((entry) => entry.name)).not.toContain("accent2");
    });

    it("reads a bitmap as RGB565, #202020 as outside", () => {
        const bgra = Uint8Array.from([0x20, 0x20, 0x20, 255, 0x4f, 0x11, 0xfa, 255]);
        const out = image_from_bitmap(bgra, 2, 1, "bgra");
        expect(Array.from(out.outside)).toStrictEqual([1, 0]);
        expect(out.px[1]).toBe(to565(0xfa, 0x11, 0x4f));
    });
});
