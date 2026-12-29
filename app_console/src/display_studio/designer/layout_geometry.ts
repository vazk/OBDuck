// Content shapes on the panel, and the geometry the layout checks need.
//
// A style's content shape is the outer edge of what a kind draws, as ratios of the widget's bounds,
// or of S, the largest square centred in them, for radial kinds (docs/18, `content_shape_rule`).
// `content_shapes_of()` places a widget's shapes on the panel, in pixels, after picking the
// variant's or the level bar's set and dropping the shapes whose `when` does not hold. The
// predicates below are what `design_check.ts` holds them to: the safe circle, the badge zone, the
// other widgets' shapes and the allowed overlap inside a dial.
//
// A dial's or dual's circle carries `keep_clear`, the open bottom of its sweep, where it draws
// nothing: the circle minus that rectangle is its content. The rectangle reaches the bottom of S,
// below the circle, so a shape inside it, or below it, is clear of the circle by at least its
// distance to the rectangle's other three sides. The safe-circle check keeps the whole circle.

import { shape_applies, type KindSheet } from "../catalogue/gauge_styles";
import type { GaugeInstance, PixelBounds } from "../domain/model";

/** A rectangle on the panel, in pixels. */
export interface PanelRect {
    x: number;
    y: number;
    width: number;
    height: number;
}

export type PanelShape =
    | { shape: "circle"; cx: number; cy: number; r: number; keep_clear?: PanelRect }
    | ({ shape: "rect" } & PanelRect);

export interface Circle {
    cx: number;
    cy: number;
    r: number;
}

/** Half a pixel: what the bounds' integer rounding can add to a shape that is exactly on a line. */
export const GEOMETRY_TOLERANCE_PX = 0.5;

/** S, the largest square centred in the bounds. */
export const square_of = (bounds: PixelBounds): PixelBounds => {
    const side = Math.min(bounds.width, bounds.height);
    return { x: bounds.x + (bounds.width - side) / 2, y: bounds.y + (bounds.height - side) / 2, width: side, height: side };
};

/** The widget's content shapes on the panel, in pixels. */
export const content_shapes_of = (sheet: KindSheet, widget: GaugeInstance): PanelShape[] => {
    const base_shapes = widget.kind === "number" && widget.flags.show_level_bar && sheet.content_shapes_with_level_bar !== null
        ? sheet.content_shapes_with_level_bar
        : sheet.content_shapes_by_variant[widget.variant] ?? sheet.content_shapes;
    const { bounds } = widget;
    const square = square_of(bounds);
    return base_shapes
        .filter((shape) => shape_applies(shape, widget.flags, bounds.width, bounds.height))
        .map((shape): PanelShape => {
            const frame = shape.of_s ? square : bounds;
            if (shape.shape === "circle") {
                const clear = shape.keep_clear;
                return {
                    shape: "circle",
                    cx: frame.x + shape.cx * frame.width,
                    cy: frame.y + shape.cy * frame.height,
                    r: shape.r * Math.min(frame.width, frame.height),
                    ...(clear === null ? {} : {
                        keep_clear: {
                            x: frame.x + clear.x * frame.width,
                            y: frame.y + clear.y * frame.height,
                            width: clear.w * frame.width,
                            height: clear.h * frame.height
                        }
                    })
                };
            }
            return {
                shape: "rect",
                x: frame.x + shape.x * frame.width,
                y: frame.y + shape.y * frame.height,
                width: shape.w * frame.width,
                height: shape.h * frame.height
            };
        });
};

const corners = (rect: Extract<PanelShape, { shape: "rect" }>): [number, number][] => [
    [rect.x, rect.y],
    [rect.x + rect.width, rect.y],
    [rect.x, rect.y + rect.height],
    [rect.x + rect.width, rect.y + rect.height]
];

/** The distance from a point to the shape's farthest point. */
export const farthest_distance = (shape: PanelShape, x: number, y: number): number =>
    shape.shape === "circle"
        ? Math.hypot(shape.cx - x, shape.cy - y) + shape.r
        : Math.max(...corners(shape).map(([cx, cy]) => Math.hypot(cx - x, cy - y)));

/** Whether every point of the shape lies inside the circle. */
export const shape_inside_circle = (shape: PanelShape, circle: Circle): boolean =>
    farthest_distance(shape, circle.cx, circle.cy) <= circle.r + GEOMETRY_TOLERANCE_PX;

/** The distance from a point to the nearest point of a rectangle; 0 inside it. */
const point_to_rect = (x: number, y: number, rect: Extract<PanelShape, { shape: "rect" }>): number => {
    const dx = Math.max(rect.x - x, 0, x - (rect.x + rect.width));
    const dy = Math.max(rect.y - y, 0, y - (rect.y + rect.height));
    return Math.hypot(dx, dy);
};

/**
 * How far `shape` lies inside a circle's keep-clear rectangle, taken as reaching down without end
 * (nothing of the circle is below it): the distance to its left, right or top side. Negative
 * infinity when the shape is not wholly inside, or the circle names no rectangle.
 */
const inside_keep_clear = (shape: PanelShape, other: PanelShape): number => {
    const clear = other.shape === "circle" ? other.keep_clear : undefined;
    if (clear === undefined) {
        return Number.NEGATIVE_INFINITY;
    }
    const [left, right, top] = shape.shape === "circle"
        ? [shape.cx - shape.r, shape.cx + shape.r, shape.cy - shape.r]
        : [shape.x, shape.x + shape.width, shape.y];
    const inset = Math.min(left - clear.x, clear.x + clear.width - right, top - clear.y);
    return inset >= 0 ? inset : Number.NEGATIVE_INFINITY;
};

/** `shape_gap()` without the keep-clear rectangles: each shape whole. */
const outline_gap = (left: PanelShape, right: PanelShape): number => {
    if (left.shape === "circle" && right.shape === "circle") {
        return Math.hypot(left.cx - right.cx, left.cy - right.cy) - left.r - right.r;
    }
    if (left.shape === "circle" || right.shape === "circle") {
        const circle = (left.shape === "circle" ? left : right) as Extract<PanelShape, { shape: "circle" }>;
        const rect = (left.shape === "rect" ? left : right) as Extract<PanelShape, { shape: "rect" }>;
        return point_to_rect(circle.cx, circle.cy, rect) - circle.r;
    }
    const a = left as Extract<PanelShape, { shape: "rect" }>;
    const b = right as Extract<PanelShape, { shape: "rect" }>;
    const dx = Math.max(b.x - (a.x + a.width), a.x - (b.x + b.width));
    const dy = Math.max(b.y - (a.y + a.height), a.y - (b.y + b.height));
    if (dx < 0 && dy < 0) {
        return Math.max(dx, dy);
    }
    return Math.hypot(Math.max(dx, 0), Math.max(dy, 0));
};

/**
 * The gap between two shapes: positive when they are apart, zero or negative when they touch or
 * overlap. Apart, it is the true distance, or less; overlapping, a circle against a rectangle is
 * negative by how far the circle reaches past the rectangle's nearest point to its centre, which
 * is all "overlaps or not" needs. A shape wholly inside a circle's keep-clear rectangle is apart
 * from that circle by at least its distance to the rectangle's sides.
 */
export const shape_gap = (left: PanelShape, right: PanelShape): number =>
    Math.max(outline_gap(left, right), inside_keep_clear(left, right), inside_keep_clear(right, left));

/** Whether two shapes share any area. Touching edges do not count. */
export const shapes_overlap = (left: PanelShape, right: PanelShape): boolean => shape_gap(left, right) < 0;

/** Whether the bounds lie inside the other bounds. */
export const bounds_inside = (inner: PixelBounds, outer: PixelBounds): boolean =>
    inner.x >= outer.x && inner.y >= outer.y &&
    inner.x + inner.width <= outer.x + outer.width &&
    inner.y + inner.height <= outer.y + outer.height;
