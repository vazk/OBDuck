// Primitives as SVG markup, the way `tools/gauge_gen/gen.py` writes the drawings Chromium turned
// into the golden images: an arc is a path with one `A` command, a ring a stroked circle, a dashed
// piece a stroke-dasharray with its offset, text a `<text>` in the palette's face. Pure: the
// renderer puts the markup into an `<svg>` whose viewBox is the widget's bounds (or the panel),
// and the golden check renders the same markup.

import { LABEL_FACE, VALUE_FACES, type FontFace } from "./fonts";
import type { Dash, Prim } from "./prims";
import type { ValueFontId } from "../domain/gauge_enums";

/** gen.py's n(): one decimal, trailing zero dropped, as the golden images' numbers are written. */
const n = (value: number): string => {
    const text = value.toFixed(1).replace(/\.0$/u, "");
    return text === "-0" ? "0" : text;
};

/** gen.py's nd(): an arc's ends and radius, and a segment or tick pattern's numbers (its dash
 * lengths, offset and geometry), to 1/10,000 px, trailing zeros dropped: so an arc of exactly 180
 * degrees lies on its circle, and a pattern on its pitch along the whole sweep. */
const nd = (value: number): string => {
    const text = value.toFixed(4).replace(/\.?0+$/u, "");
    return text === "-0" ? "0" : text;
};

const escape = (text: string): string =>
    text.replace(/&/gu, "&amp;").replace(/</gu, "&lt;").replace(/>/gu, "&gt;").replace(/"/gu, "&quot;");

const point = (cx: number, cy: number, r: number, a: number): [number, number] => {
    const t = a * Math.PI / 180;
    return [cx + r * Math.cos(t), cy + r * Math.sin(t)];
};

const dash_attributes = (dash: Dash | null): string =>
    dash === null ? "" : ` stroke-dasharray="${nd(dash.on)} ${nd(dash.off)}"${dash.offset === 0 ? "" : ` stroke-dashoffset="${nd(dash.offset)}"`}`;

/** The number format of a line's geometry: nd() for a segment or tick pattern, n() otherwise. */
const geometry_format = (dash: Dash | null): ((value: number) => string) => (dash?.pitch === true ? nd : n);

/** The CSS font-family of a face, with a fallback while it loads. */
export const family_of = (face: FontFace): string => `'${face.family}', sans-serif`;

const value_face = (font_id: string): FontFace => VALUE_FACES[font_id as ValueFontId] ?? VALUE_FACES.nunito_800;

const path_data = (points: readonly (readonly [number, number])[], closed: boolean): string => {
    const [first, ...rest] = points;
    if (first === undefined) {
        return "";
    }
    return `M${n(first[0])} ${n(first[1])}${rest.map(([x, y]) => `L${n(x)} ${n(y)}`).join("")}${closed ? "Z" : ""}`;
};

/** One primitive as SVG. `font_id` is the palette's value face. */
export const prim_markup = (prim: Prim, font_id: string): string => {
    const id = `data-part="${prim.part}"`;
    switch (prim.type) {
        case "arc": {
            if (prim.a1 - prim.a0 >= 359.99) {
                return `<circle ${id} cx="${n(prim.cx)}" cy="${n(prim.cy)}" r="${n(prim.r)}" fill="none" stroke="${prim.color}" stroke-width="${n(prim.w)}"${dash_attributes(prim.dash)}/>`;
            }
            const [x0, y0] = point(prim.cx, prim.cy, prim.r, prim.a0);
            const [x1, y1] = point(prim.cx, prim.cy, prim.r, prim.a1);
            const large = prim.a1 - prim.a0 > 180 ? 1 : 0;
            return `<path ${id} d="M${nd(x0)} ${nd(y0)}A${nd(prim.r)} ${nd(prim.r)} 0 ${String(large)} 1 ${nd(x1)} ${nd(y1)}" fill="none" stroke="${prim.color}" stroke-width="${n(prim.w)}" stroke-linecap="${prim.cap}"${dash_attributes(prim.dash)}/>`;
        }
        case "line": {
            const q = geometry_format(prim.dash);
            return `<line ${id} x1="${q(prim.x0)}" y1="${q(prim.y0)}" x2="${q(prim.x1)}" y2="${q(prim.y1)}" stroke="${prim.color}" stroke-width="${n(prim.w)}" stroke-linecap="${prim.cap}"${dash_attributes(prim.dash)}/>`;
        }
        case "polygon":
            return `<polygon ${id} points="${prim.points.map(([x, y]) => `${n(x)},${n(y)}`).join(" ")}" fill="${prim.color}"/>`;
        case "disc":
            return `<circle ${id} cx="${n(prim.cx)}" cy="${n(prim.cy)}" r="${n(prim.r)}" fill="${prim.color}"/>`;
        case "rect":
            return `<rect ${id} x="${n(prim.x)}" y="${n(prim.y)}" width="${n(prim.w)}" height="${n(prim.h)}" fill="${prim.color}"/>`;
        case "rect_border":
            return `<rect ${id} x="${n(prim.x)}" y="${n(prim.y)}" width="${n(prim.w)}" height="${n(prim.h)}" rx="${n(prim.radius)}" fill="none" stroke="${prim.color}" stroke-width="${n(prim.stroke)}"/>`;
        case "text": {
            const face = prim.face === "value" ? value_face(font_id) : LABEL_FACE;
            return `<text ${id} x="${n(prim.x)}" y="${n(prim.y)}" text-anchor="${prim.anchor}" font-family="${family_of(face)}" font-weight="${String(face.weight)}" font-size="${n(prim.size)}" fill="${prim.color}">${escape(prim.text)}</text>`;
        }
        case "path": {
            if (prim.mode === "fill") {
                const first = prim.points[0];
                const last = prim.points[prim.points.length - 1];
                if (first === undefined || last === undefined) {
                    return "";
                }
                return `<path ${id} d="${path_data(prim.points, false)}L${n(last[0])} ${n(prim.base_y)}L${n(first[0])} ${n(prim.base_y)}Z" fill="${prim.color}"/>`;
            }
            return `<path ${id} d="${path_data(prim.points, prim.closed)}" fill="none" stroke="${prim.color}" stroke-width="${n(prim.w)}" stroke-linecap="${prim.cap}" stroke-linejoin="${prim.join}"${dash_attributes(prim.dash)}/>`;
        }
    }
};

/** A list of primitives as SVG elements, in order. */
export const prims_markup = (prims: readonly Prim[], font_id: string): string => prims.map((prim) => prim_markup(prim, font_id)).join("");
