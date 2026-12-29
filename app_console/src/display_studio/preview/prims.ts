// What a widget draws, as a list of primitives in panel pixels: the Console's mirror of the
// firmware's `gauge_render/src/prims.hpp`.
//
// The painter (`painter.ts`) turns a widget's scene into this list, in the kind's draw order, and
// `svg.ts` writes it as SVG. Each primitive names the style part it draws, so the draw order can be
// applied and a test can hold every painted part to the style's tables. Angles are degrees with 0
// at 3 o'clock, clockwise (style.json's `angle_convention`). Colours are `#RRGGBB`.

import type { Part } from "./gauge_styles_generated";

export type Cap = "round" | "butt";
export type Anchor = "middle" | "start" | "end";

/** A dash pattern: on and off lengths in pixels, and the offset of its start along the stroke. */
export interface Dash {
    on: number;
    off: number;
    offset: number;
    /** A segment or tick pattern counted along a track, whose numbers SVG gets to 1/10,000 px. */
    pitch?: boolean;
}

interface PrimBase {
    part: Part;
    /** Which instance of a numbered part: a column, a ring, a trail segment. */
    instance: number;
    color: string;
}

/** A stroked arc of centre radius `r` and width `w` from `a0` to `a1`; `a1 - a0 >= 360` is a ring. */
export interface ArcPrim extends PrimBase {
    type: "arc";
    cx: number;
    cy: number;
    r: number;
    w: number;
    a0: number;
    a1: number;
    cap: Cap;
    dash: Dash | null;
}

export interface LinePrim extends PrimBase {
    type: "line";
    x0: number;
    y0: number;
    x1: number;
    y1: number;
    w: number;
    cap: Cap;
    dash: Dash | null;
}

/** A filled polygon: triangles for markers and chevrons, a quad for the needle. */
export interface PolygonPrim extends PrimBase {
    type: "polygon";
    points: readonly (readonly [number, number])[];
}

export interface DiscPrim extends PrimBase {
    type: "disc";
    cx: number;
    cy: number;
    r: number;
}

export interface RectPrim extends PrimBase {
    type: "rect";
    x: number;
    y: number;
    w: number;
    h: number;
}

/** A rectangle's outline, `w` wide, with corner radius `radius`. */
export interface RectBorderPrim extends PrimBase {
    type: "rect_border";
    x: number;
    y: number;
    w: number;
    h: number;
    radius: number;
    stroke: number;
}

/** Text whose baseline is `y`, anchored at `x`, in the palette's value face or the label face. */
export interface TextPrim extends PrimBase {
    type: "text";
    x: number;
    y: number;
    anchor: Anchor;
    face: "value" | "label";
    size: number;
    text: string;
}

/**
 * A path through `points`. A point of NaN breaks it. `stroke` draws it as a line `w` wide; `fill`
 * fills the area between each unbroken run and the horizontal line `base_y`; `closed` joins the
 * last point to the first.
 */
export interface PathPrim extends PrimBase {
    type: "path";
    points: readonly (readonly [number, number])[];
    mode: "stroke" | "fill";
    w: number;
    cap: Cap;
    join: "round" | "miter";
    dash: Dash | null;
    closed: boolean;
    base_y: number;
}

export type Prim = ArcPrim | LinePrim | PolygonPrim | DiscPrim | RectPrim | RectBorderPrim | TextPrim | PathPrim;
