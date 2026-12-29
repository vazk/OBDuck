import { describe, expect, it } from "vitest";

import { family_of, prim_markup, prims_markup } from "./svg";
import { LABEL_FACE, VALUE_FACES } from "./fonts";

describe("primitives as SVG", () => {
    it("writes an arc as one A command, its ends to 1/10,000 px and its large-arc flag past 180 degrees, and a full turn as a circle", () => {
        const base = { type: "arc", part: "track", instance: 0, color: "#370411", cx: 233, cy: 233, r: 200, w: 40, cap: "round", dash: null } as const;
        expect(prim_markup({ ...base, a0: 135, a1: 405 }, "nunito_800"))
            .toBe('<path data-part="track" d="M91.5786 374.4214A200 200 0 1 1 374.4214 374.4214" fill="none" stroke="#370411" stroke-width="40" stroke-linecap="round"/>');
        // Exactly 180 degrees: ends that only a circle of this radius joins, as gen.py writes them.
        expect(prim_markup({ ...base, r: 189.27, a0: 225, a1: 405 }, "nunito_800")).toContain('d="M99.1659 99.1659A189.27 189.27 0 0 1 366.8341 366.8341"');
        expect(prim_markup({ ...base, a0: 135, a1: 225 }, "nunito_800")).toContain(" 0 0 1 ");
        expect(prim_markup({ ...base, a0: 0, a1: 360 }, "nunito_800")).toMatch(/^<circle data-part="track" cx="233" cy="233" r="200" fill="none"/u);
    });

    it("writes a segment or tick pattern's dashes, offset and geometry to 1/10,000 px, as gen.py does", () => {
        const markup = prim_markup({ type: "line", part: "col_track", instance: 0, color: "#262A2E", x0: 0.04, y0: 0, x1: 0.04, y1: 100, w: 30, cap: "butt", dash: { on: 7.15738, off: 3, offset: 1.25, pitch: true } }, "teko_600");
        expect(markup).toContain('x1="0.04" y1="0" x2="0.04" y2="100"');
        expect(markup).toContain('stroke-dasharray="7.1574 3" stroke-dashoffset="1.25"');
        const arc = prim_markup({ type: "arc", part: "track", instance: 0, color: "#1E1E1E", cx: 233, cy: 233, r: 208.06, w: 29.8, cap: "butt", a0: 135, a1: 405, dash: { on: 15.1574, off: 3, offset: 0, pitch: true } }, "teko_600");
        expect(arc).toContain('d="M85.8794 380.1206A208.06 208.06 0 1 1 380.1206 380.1206"');
        expect(arc).toContain('stroke-width="29.8"');
        // Another dashed line, a strip's grid, keeps gen.py's one decimal.
        const grid = prim_markup({ type: "line", part: "grid", instance: 0, color: "#262A2E", x0: 55.92, y0: 195.73, x1: 419.4, y1: 195.73, w: 2.5, cap: "butt", dash: { on: 4, off: 7, offset: 0 } }, "teko_600");
        expect(grid).toContain('x1="55.9" y1="195.7" x2="419.4" y2="195.7"');
    });

    it("writes text in the palette's value face or the label face, escaped", () => {
        const value = prim_markup({ type: "text", part: "value", instance: 0, color: "#FFFFFF", x: 233, y: 289.7, anchor: "middle", face: "value", size: 140, text: "0.85" }, "orbitron_600");
        expect(value).toContain(`font-family="${family_of(VALUE_FACES.orbitron_600)}" font-weight="600" font-size="140"`);
        const label = prim_markup({ type: "text", part: "label", instance: 0, color: "#A0A0A6", x: 10, y: 20, anchor: "start", face: "label", size: 28, text: "A<B" }, "orbitron_600");
        expect(label).toContain(`font-family="${family_of(LABEL_FACE)}" font-weight="500"`);
        expect(label).toContain(">A&lt;B</text>");
    });

    it("fills a plot down to its base line, and breaks nothing it is not given", () => {
        const fill = prim_markup({ type: "path", part: "plot_fill", instance: 0, color: "#3E0414", points: [[10, 50], [20, 40], [30, 45]], mode: "fill", w: 0, cap: "butt", join: "miter", dash: null, closed: false, base_y: 60 }, "nunito_800");
        expect(fill).toContain('d="M10 50L20 40L30 45L30 60L10 60Z"');
        expect(prims_markup([], "nunito_800")).toBe("");
    });
});
