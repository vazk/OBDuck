// The compiled styles as the designer needs them: `schema/gauge_styles/index.json` and each
// `<style_id>/style.json`, typed (D-100, docs/18).
//
// The designer reads four things from a style: its palettes (the seven colour roles, the face and
// whether the palette is single-hue), each kind's content shape (the outer edge of what the kind
// draws, which the layout checks hold to the safe circle and the badge zone), each kind's size
// steps (which parts a small widget drops), and each kind's draw order (which fields the style
// draws at all, so a field it does not is kept and shown inactive). Geometry, colours of parts and
// state appearance are the preview renderer's and the firmware's, from GV5's generated tables;
// they are not read here.
//
// `parse_gauge_style_book()` is pure and refuses a file that does not hold together, naming the
// first thing that does not; `load.ts` reads the files in the main process and in tests, and the
// renderer gets the same JSON bundled as data.

import {
    GAUGE_KINDS,
    is_gauge_kind,
    is_gauge_style_id,
    is_value_font_id,
    WIDGET_FLAG_NAMES,
    type GaugeKind,
    type GaugeStyleId,
    type ValueFontId,
    type WidgetFlagName
} from "../domain/gauge_enums";
import type { GaugeColors, WidgetFlags } from "../domain/model";
import { CatalogueError } from "./gauge_catalogue";

/** One term of a content shape's `when`: a flag, or a bound on the widget's height or width. */
export type ShapeCondition =
    | { flag: WidgetFlagName }
    | { dimension: "height" | "width"; at_least: number };

interface ShapeBase {
    /** Ratios of S, the largest square centred in the bounds, rather than of width and height. */
    of_s: boolean;
    /** Every term must hold for the shape to be drawn; empty means always. */
    when: readonly ShapeCondition[];
}

/** A rectangle in the same ratios as the shape that names it. */
export interface ShapeRect {
    x: number;
    y: number;
    w: number;
    h: number;
}

/**
 * A content shape as `style.json` gives it: ratios of the widget's bounds (or of S). A circle may
 * name `keep_clear`, the open bottom of a dial's or dual's sweep: the circle minus that rectangle
 * is what the kind draws.
 */
export type ContentShape =
    | (ShapeBase & { shape: "circle"; cx: number; cy: number; r: number; keep_clear: ShapeRect | null })
    | (ShapeBase & { shape: "rect"; x: number; y: number; w: number; h: number });

/** A size step: at `min_px` and above, the kind draws `show`. Steps are largest first. */
export interface SizeStep {
    min_px: number;
    /** `bounds` measures S, the smaller side; `height` measures the height. */
    measure: "bounds" | "height";
    show: readonly string[];
}

export interface KindSheet {
    kind: GaugeKind;
    /** Radial kinds are drawn in S, the largest square centred in the bounds. */
    radial: boolean;
    /** The kind's content shapes; by variant when the style gives them so. */
    content_shapes: readonly ContentShape[];
    content_shapes_by_variant: Readonly<Record<number, readonly ContentShape[]>>;
    /** `number`'s shapes when it shows its level bar. */
    content_shapes_with_level_bar: readonly ContentShape[] | null;
    takes_thresholds: boolean;
    takes_origin_target: boolean;
    variants: readonly number[];
    /** Every part of the draw order, a "a / b" entry split into its parts. */
    parts: readonly string[];
    size_steps: readonly SizeStep[];
}

export interface PaletteSheet {
    palette_id: string;
    /** A name for the palette's ID: `soft_slate` is "Soft slate". */
    name: string;
    /** The style whose palette it is. */
    home_style: GaugeStyleId;
    light_face: boolean;
    single_hue: boolean;
    font_id: ValueFontId;
    colors: GaugeColors;
}

export interface StyleSheet {
    style_id: GaugeStyleId;
    name: string;
    /** In the style's order: the first is its dark default. */
    palettes: readonly PaletteSheet[];
    kinds: Readonly<Record<GaugeKind, KindSheet>>;
}

/** Every style in `index.json`'s order. */
export interface GaugeStyleBook {
    styles: readonly StyleSheet[];
}

type Json = unknown;

const fail = (path: string, message: string): never => {
    throw new CatalogueError(`${path}: ${message}`);
};

const object_at = (value: Json, path: string): Record<string, Json> =>
    typeof value === "object" && value !== null && !Array.isArray(value) ? value as Record<string, Json> : fail(path, "not an object");

const array_at = (value: Json, path: string): Json[] => Array.isArray(value) ? value : fail(path, "not an array");

const number_at = (value: Json, path: string): number =>
    typeof value === "number" && Number.isFinite(value) ? value : fail(path, "not a finite number");

const string_at = (value: Json, path: string): string => typeof value === "string" ? value : fail(path, "not a string");

const boolean_at = (value: Json, path: string): boolean => typeof value === "boolean" ? value : fail(path, "not a boolean");

/** `show_peak and height >= 380` as its terms. A term this reader does not know is refused, so a
 * style cannot add a condition the layout checks would silently ignore. */
const parse_condition = (text: string, path: string): ShapeCondition[] =>
    text.split(" and ").map((term) => {
        const trimmed = term.trim();
        if ((WIDGET_FLAG_NAMES as readonly string[]).includes(trimmed)) {
            return { flag: trimmed as WidgetFlagName };
        }
        const bound = /^(height|width) >= (\d+(?:\.\d+)?)$/u.exec(trimmed);
        if (bound?.[1] !== undefined && bound[2] !== undefined) {
            return { dimension: bound[1] as "height" | "width", at_least: Number(bound[2]) };
        }
        return fail(path, `'${trimmed}' is not a condition the designer reads`);
    });

const parse_shape = (value: Json, path: string, radial: boolean): ContentShape => {
    const fields = object_at(value, path);
    const of = fields["of"];
    const base: ShapeBase = {
        // content_shape_rule: ratios of the bounds, "of S for radial kinds".
        of_s: of === undefined ? radial : string_at(of, `${path}.of`) === "S",
        when: fields["when"] === undefined ? [] : parse_condition(string_at(fields["when"], `${path}.when`), `${path}.when`)
    };
    const shape = string_at(fields["shape"], `${path}.shape`);
    if (shape === "circle") {
        const clear = fields["keep_clear"] === undefined ? undefined : object_at(fields["keep_clear"], `${path}.keep_clear`);
        return {
            ...base, shape,
            cx: number_at(fields["cx"], `${path}.cx`), cy: number_at(fields["cy"], `${path}.cy`), r: number_at(fields["r"], `${path}.r`),
            keep_clear: clear === undefined ? null : {
                x: number_at(clear["x"], `${path}.keep_clear.x`), y: number_at(clear["y"], `${path}.keep_clear.y`),
                w: number_at(clear["w"], `${path}.keep_clear.w`), h: number_at(clear["h"], `${path}.keep_clear.h`)
            }
        };
    }
    if (shape === "rect") {
        return {
            ...base, shape,
            x: number_at(fields["x"], `${path}.x`), y: number_at(fields["y"], `${path}.y`),
            w: number_at(fields["w"], `${path}.w`), h: number_at(fields["h"], `${path}.h`)
        };
    }
    return fail(`${path}.shape`, `'${shape}' is not a circle or a rect`);
};

const parse_shapes = (value: Json, path: string, radial: boolean): ContentShape[] =>
    array_at(value, path).map((item, index) => parse_shape(item, `${path}[${String(index)}]`, radial));

const parse_kind = (kind: GaugeKind, value: Json, path: string): KindSheet => {
    const fields = object_at(value, path);
    const radial = string_at(fields["ratio_base"], `${path}.ratio_base`).startsWith("S ");
    const kind_fields = object_at(fields["fields"], `${path}.fields`);
    const shape_value = fields["content_shape"];
    let content_shapes: ContentShape[];
    const by_variant: Record<number, ContentShape[]> = {};
    if (Array.isArray(shape_value)) {
        content_shapes = parse_shapes(shape_value, `${path}.content_shape`, radial);
    } else {
        const variants = object_at(shape_value, `${path}.content_shape`);
        for (const [variant, shapes] of Object.entries(variants)) {
            if (!/^\d+$/u.test(variant)) {
                fail(`${path}.content_shape.${variant}`, "is not a variant");
            }
            by_variant[Number(variant)] = parse_shapes(shapes, `${path}.content_shape.${variant}`, radial);
        }
        content_shapes = by_variant[0] ?? fail(`${path}.content_shape`, "has no variant 0");
    }
    const level_bar = fields["content_shape_with_level_bar"];
    const draw_order = array_at(fields["draw_order"], `${path}.draw_order`);
    return {
        kind,
        radial,
        content_shapes,
        content_shapes_by_variant: by_variant,
        content_shapes_with_level_bar: level_bar === undefined ? null : parse_shapes(level_bar, `${path}.content_shape_with_level_bar`, radial),
        takes_thresholds: kind_fields["thresholds"] !== "none",
        takes_origin_target: kind_fields["origin_target"] === true,
        variants: kind_fields["variants"] === undefined
            ? [0]
            : array_at(kind_fields["variants"], `${path}.fields.variants`).map((item, index) => number_at(item, `${path}.fields.variants[${String(index)}]`)),
        parts: draw_order.flatMap((item, index) =>
            string_at(object_at(item, `${path}.draw_order[${String(index)}]`)["part"], `${path}.draw_order[${String(index)}].part`)
                .split("/").map((part) => part.trim())),
        size_steps: array_at(fields["size_steps"], `${path}.size_steps`).map((item, index): SizeStep => {
            const at = `${path}.size_steps[${String(index)}]`;
            const step = object_at(item, at);
            const bounds = step["min_bounds_px"];
            return {
                min_px: number_at(bounds ?? step["min_height_px"], `${at}.min_bounds_px`),
                measure: bounds === undefined ? "height" : "bounds",
                show: array_at(step["show"], `${at}.show`).map((part, part_index) => string_at(part, `${at}.show[${String(part_index)}]`))
            };
        })
    };
};

const rgb_of_hex = (value: Json, path: string): number => {
    const text = string_at(value, path);
    return /^#[0-9a-fA-F]{6}$/u.test(text) ? Number.parseInt(text.slice(1), 16) : fail(path, `'${text}' is not #RRGGBB`);
};

const palette_name = (palette_id: string): string => {
    const words = palette_id.replaceAll("_", " ");
    return words.charAt(0).toUpperCase() + words.slice(1);
};

const parse_palette = (value: Json, path: string, home_style: GaugeStyleId): PaletteSheet => {
    const fields = object_at(value, path);
    const roles = object_at(fields["roles"], `${path}.roles`);
    const role = (name: string): number => rgb_of_hex(object_at(roles[name], `${path}.roles.${name}`)["hex"], `${path}.roles.${name}.hex`);
    const palette_id = string_at(fields["palette_id"], `${path}.palette_id`);
    const font_id = string_at(fields["font_id"], `${path}.font_id`);
    const face = string_at(fields["face"], `${path}.face`);
    if (face !== "dark" && face !== "light") {
        fail(`${path}.face`, `'${face}' is not dark or light`);
    }
    return {
        palette_id,
        name: palette_name(palette_id),
        home_style,
        light_face: face === "light",
        single_hue: boolean_at(fields["single_hue"], `${path}.single_hue`),
        font_id: is_value_font_id(font_id) ? font_id : fail(`${path}.font_id`, `'${font_id}' is not a value font`),
        colors: {
            background_rgb: role("background"),
            foreground_rgb: role("foreground"),
            accent_rgb: role("accent"),
            muted_rgb: role("muted"),
            warning_rgb: role("warning"),
            track_rgb: role("track"),
            accent2_rgb: role("accent2")
        }
    };
};

/** One `style.json`. */
export const parse_style_sheet = (value: Json): StyleSheet => {
    const fields = object_at(value, "style");
    const style_id = string_at(fields["style_id"], "style.style_id");
    if (!is_gauge_style_id(style_id)) {
        fail("style.style_id", `'${style_id}' is not a Gauge style`);
    }
    const path = `styles.${style_id}`;
    const kinds_json = object_at(fields["kinds"], `${path}.kinds`);
    const kinds: Partial<Record<GaugeKind, KindSheet>> = {};
    for (const [kind, sheet] of Object.entries(kinds_json)) {
        if (!is_gauge_kind(kind)) {
            fail(`${path}.kinds.${kind}`, "is not a widget kind");
        }
        kinds[kind as GaugeKind] = parse_kind(kind as GaugeKind, sheet, `${path}.kinds.${kind}`);
    }
    for (const kind of GAUGE_KINDS) {
        if (kinds[kind] === undefined) {
            fail(`${path}.kinds`, `has no ${kind}`);
        }
    }
    return {
        style_id: style_id as GaugeStyleId,
        name: string_at(fields["name"], `${path}.name`),
        palettes: array_at(fields["palettes"], `${path}.palettes`).map((palette, index) =>
            parse_palette(palette, `${path}.palettes[${String(index)}]`, style_id as GaugeStyleId)),
        kinds: kinds as Record<GaugeKind, KindSheet>
    };
};

/**
 * The style book from `index.json` and every style it lists, by `style_id`. The index's order
 * is kept, and each style's palettes must be the ones the index names, in its order.
 */
export const parse_gauge_style_book = (index_json: Json, style_json_by_id: Readonly<Record<string, Json>>): GaugeStyleBook => {
    const index = object_at(index_json, "index");
    const styles = array_at(index["styles"], "index.styles").map((entry, position) => {
        const at = `index.styles[${String(position)}]`;
        const fields = object_at(entry, at);
        const style_id = string_at(fields["style_id"], `${at}.style_id`);
        const json = style_json_by_id[style_id] ?? fail(at, `style '${style_id}' has no style.json`);
        const sheet = parse_style_sheet(json);
        if (sheet.style_id !== style_id) {
            fail(at, `style.json names '${sheet.style_id}'`);
        }
        const palettes = array_at(fields["palettes"], `${at}.palettes`).map((item, index_of) => string_at(item, `${at}.palettes[${String(index_of)}]`));
        if (JSON.stringify(palettes) !== JSON.stringify(sheet.palettes.map((palette) => palette.palette_id))) {
            fail(at, `palettes ${palettes.join(", ")} are not style.json's`);
        }
        return sheet;
    });
    return { styles };
};

/** A style by its ID. */
export const style_sheet_of = (book: GaugeStyleBook, style_id: string): StyleSheet =>
    book.styles.find((style) => style.style_id === style_id) ?? fail("styles", `no style '${style_id}'`);

/** A palette by its ID, from whichever style it belongs to; undefined for one no style has (a
 * migrated format 1 style's `custom`). */
export const palette_sheet_of = (book: GaugeStyleBook, palette_id: string): PaletteSheet | undefined =>
    book.styles.flatMap((style) => style.palettes).find((palette) => palette.palette_id === palette_id);

/** Whether the content shape is drawn for a widget with these flags and bounds. */
export const shape_applies = (shape: ContentShape, flags: WidgetFlags, width: number, height: number): boolean =>
    shape.when.every((term) => "flag" in term
        ? flags[term.flag]
        : (term.dimension === "height" ? height : width) >= term.at_least);
