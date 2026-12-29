// What the designer blocks and what it warns about (EDITOR_NOTES, "Block or warn").
//
// `check_design()` lists every issue of a document, each `block` or `warn`:
//
//   block   a content shape that leaves the safe circle (the style's shapes, not the bounds
//           rectangle); a widget below its type's minimum size; a limit exceeded; a label that is
//           not printable ASCII or is longer than 15 characters; a scale whose minimum is not
//           below its maximum, or whose widest value needs more than 5 characters; a threshold,
//           target or origin outside the scale; `columns` channels of different unit or
//           conversion.
//   warn    an overlap that is not the allowed one; a gap under 6 px between content shapes; a
//           light palette; a palette borrowed from another style; a proposed signal; a widget
//           smaller than its type draws it (a custom widget: below its kind's largest size step),
//           with the parts it drops; `dual`, or an `xy` reference run, in a single-hue palette; a
//           content shape in the degraded-badge zone (a dial's open bottom is not in its shape).
//
// The layout rules come from `design_rules.json` and the content shapes, size steps and palettes
// from each style's `style.json`. The rules a bundle has a field for (labels, scales, thresholds,
// columns, limits) are the document validator's own, so the designer and the compiler cannot
// disagree about them: their errors become blocks here.
//
// `new_blocks()` is how an edit is blocked: an edit that adds a block the document did not have is
// refused, and its message is the first new block's. An issue the document already had does not
// block an edit, so a layout loaded with one can still be repaired.

import type { DesignRules, GaugeCatalogue, GaugeType, RecipeWidget } from "../catalogue/gauge_catalogue";
import { palette_sheet_of, type GaugeStyleBook, type KindSheet, type PaletteSheet } from "../catalogue/gauge_styles";
import { GAUGE_KINDS, type GaugeKind } from "../domain/gauge_enums";
import type { DisplayDocument, GaugeInstance, GaugeStyle, SignalCatalogEntry } from "../domain/model";
import { validate_display_document, type DisplayValidationIssueCode } from "../domain/validation";
import {
    bounds_inside,
    content_shapes_of,
    farthest_distance,
    GEOMETRY_TOLERANCE_PX,
    shape_gap,
    shape_inside_circle,
    shapes_overlap,
    square_of,
    type Circle,
    type PanelShape
} from "./layout_geometry";
import { gauge_name } from "./names";

/** What the designer reads: the catalogue, the styles and the dictionary. */
export interface DesignerContext {
    catalogue: GaugeCatalogue;
    styles: GaugeStyleBook;
    signals: readonly SignalCatalogEntry[];
}

export type DesignSeverity = "block" | "warn";

export type DesignIssueCode =
    // Blocks.
    | "OUTSIDE_SAFE_CIRCLE"
    | "BELOW_MIN_SIZE"
    | "LIMIT_EXCEEDED"
    | "LABEL_INVALID"
    | "SCALE_INVALID"
    | "VALUE_TOO_WIDE"
    | "OUTSIDE_SCALE"
    | "COLUMNS_MIXED"
    // Warnings.
    | "OVERLAP"
    | "GAP_TOO_SMALL"
    | "LIGHT_PALETTE"
    | "BORROWED_PALETTE"
    | "PROPOSED_SIGNAL"
    | "SIZE_STEP"
    | "SINGLE_HUE"
    | "BADGE_ZONE";

export interface DesignIssue {
    severity: DesignSeverity;
    code: DesignIssueCode;
    /** The view it is in, or null for the whole layout. */
    view_id: string | null;
    /** The widgets it is about, the first being the one to select. */
    widget_ids: readonly string[];
    message: string;
    /** Identifies the issue across edits: a code and where it is. */
    key: string;
}

/** The validator's codes the designer blocks on, by its own code. */
const BLOCKED_VALIDATION_CODES: Partial<Record<DisplayValidationIssueCode, DesignIssueCode>> = {
    LABEL_INVALID: "LABEL_INVALID",
    LABEL_TOO_LONG: "LABEL_INVALID",
    SCALE_INVALID: "SCALE_INVALID",
    DECIMALS_INVALID: "SCALE_INVALID",
    VALUE_TOO_WIDE: "VALUE_TOO_WIDE",
    THRESHOLD_INVALID: "OUTSIDE_SCALE",
    TARGET_INVALID: "OUTSIDE_SCALE",
    ORIGIN_INVALID: "OUTSIDE_SCALE",
    COLUMNS_MISMATCH: "COLUMNS_MIXED",
    VIEW_LIMIT_EXCEEDED: "LIMIT_EXCEEDED",
    STYLE_LIMIT_EXCEEDED: "LIMIT_EXCEEDED",
    WIDGET_LIMIT_EXCEEDED: "LIMIT_EXCEEDED",
    CHANNEL_LIMIT_EXCEEDED: "LIMIT_EXCEEDED",
    REFERENCE_POINT_LIMIT_EXCEEDED: "LIMIT_EXCEEDED"
};

/** The fraction of a dial's size, from its centre, that a widget overlapping it must stay within. */
const ALLOWED_OVERLAP_RATIO = 0.36;

/** A style's minimum-size factor from `style_exceptions` ("min_size_px is multiplied by 1.25"). */
export const min_size_factor = (rules: DesignRules, gauge_style: string): number => {
    for (const note of rules.style_exceptions[gauge_style] ?? []) {
        const match = /min_size_px is multiplied by (\d+(?:\.\d+)?)/u.exec(note);
        if (match?.[1] !== undefined) {
            return Number(match[1]);
        }
    }
    return 1;
};

/** Whether `style_exceptions` says every palette of the style is single-hue (`tick_scale`). */
const style_is_single_hue = (rules: DesignRules, gauge_style: string): boolean =>
    (rules.style_exceptions[gauge_style] ?? []).some((note) => /single-hue/u.test(note));

/** Whether a palette is single-hue: its own flag, or its style's exception note. */
export const palette_is_single_hue = (rules: DesignRules, palette: PaletteSheet): boolean =>
    palette.single_hue || style_is_single_hue(rules, palette.home_style);

const recipes_of = (type: GaugeType): readonly (readonly RecipeWidget[])[] => [type.recipe, ...Object.values(type.recipe_by_style)];

/**
 * A widget's minimum size before its style's factor. A widget of a type built as one widget takes
 * the type's `min_size_px`. A widget of a recipe takes its slot of the type's minimum: the size it
 * has when the type is at its minimum. A widget with no type takes the first type in the toolbox
 * built as one widget of its kind, or, for a kind only recipes build (`bar`), the smallest slot of
 * any recipe.
 */
export const base_min_size = (catalogue: GaugeCatalogue, widget: Pick<GaugeInstance, "kind" | "type_ref" | "type_group">): [number, number] | null => {
    const slot_minimum = (type: GaugeType, recipe: RecipeWidget): [number, number] =>
        [recipe.slot[2] * type.min_size_px[0], recipe.slot[3] * type.min_size_px[1]];
    const type = widget.type_ref === undefined ? undefined : catalogue.types.find((candidate) => candidate.type_id === widget.type_ref);
    if (type !== undefined) {
        if (type.recipe.length === 1 && type.recipe[0]!.kind === widget.kind) {
            return [type.min_size_px[0], type.min_size_px[1]];
        }
        const channels = widget.type_group?.type_channels;
        const matches = recipes_of(type).flat().filter((recipe) => recipe.kind === widget.kind &&
            (channels === undefined || JSON.stringify(recipe.channels) === JSON.stringify(channels)));
        if (matches.length > 0) {
            const sizes = matches.map((recipe) => slot_minimum(type, recipe));
            return [Math.min(...sizes.map((size) => size[0])), Math.min(...sizes.map((size) => size[1]))];
        }
    }
    const ordered = catalogue.rules.toolbox.order
        .map((type_id) => catalogue.types.find((candidate) => candidate.type_id === type_id))
        .filter((candidate): candidate is GaugeType => candidate !== undefined);
    const single = ordered.find((candidate) => candidate.recipe.length === 1 && candidate.recipe[0]!.kind === widget.kind);
    if (single !== undefined) {
        return [single.min_size_px[0], single.min_size_px[1]];
    }
    const slots = ordered.flatMap((candidate) => recipes_of(candidate).flat()
        .filter((recipe) => recipe.kind === widget.kind)
        .map((recipe) => slot_minimum(candidate, recipe)));
    return slots.length === 0 ? null : [Math.min(...slots.map((size) => size[0])), Math.min(...slots.map((size) => size[1]))];
};

/** A widget's minimum size in a style, rounded up to whole pixels. */
export const min_size_of = (context: DesignerContext, widget: GaugeInstance, gauge_style: string): [number, number] | null => {
    const base = base_min_size(context.catalogue, widget);
    if (base === null) {
        return null;
    }
    const factor = min_size_factor(context.catalogue.rules, gauge_style);
    return [Math.ceil(base[0] * factor - 1e-9), Math.ceil(base[1] * factor - 1e-9)];
};

/** The parts a flag turns off anyway, so a size step dropping them drops nothing the user sees. */
const part_shown = (part: string, widget: GaugeInstance): boolean => {
    if (part.startsWith("peak")) {
        return widget.flags.show_peak;
    }
    if (part === "label") {
        return widget.flags.show_label;
    }
    if (part === "value") {
        return widget.flags.show_value;
    }
    return true;
};

/** The parts a kind's size step shows at a widget size. */
const parts_at = (sheet: KindSheet, size: { width: number; height: number }): readonly string[] =>
    sheet.size_steps.find((step) => (step.measure === "bounds" ? Math.min(size.width, size.height) : size.height) >= step.min_px)?.show ?? [];

/**
 * The parts the widget shows at `designed` and not at its own size, in order; without `designed`,
 * the parts of the kind's largest size step.
 */
export const dropped_parts = (sheet: KindSheet, widget: GaugeInstance, designed?: { width: number; height: number }): string[] => {
    const [largest] = sheet.size_steps;
    if (largest === undefined) {
        return [];
    }
    const shown = new Set(parts_at(sheet, widget.bounds));
    return (designed === undefined ? largest.show : parts_at(sheet, designed)).filter((part) => !shown.has(part) && part_shown(part, widget));
};

/**
 * The size a widget's parts are measured against for the size-step warning: the size its type
 * gives it. A widget of a predefined gauge is at that size by construction, its slot of the
 * gauge's area, so it drops only what its type drops by design (a quad split's cells are below
 * the full step at any size). A customised widget of a type takes the smallest slot of its kind
 * at the type's default size, so only resizing it below that warns. A custom widget, with no
 * type, takes the kind's largest step: undefined here.
 */
export const designed_size = (catalogue: GaugeCatalogue, widget: GaugeInstance): { width: number; height: number } | undefined => {
    const type = widget.type_ref === undefined ? undefined : catalogue.types.find((candidate) => candidate.type_id === widget.type_ref);
    if (type === undefined) {
        return undefined;
    }
    if (widget.type_group !== undefined) {
        return widget.bounds;
    }
    const [width, height] = catalogue.rules.toolbox.default_size_px[type.type_id] ?? [0, 0];
    const slots = recipes_of(type).flat().filter((recipe) => recipe.kind === widget.kind)
        .map((recipe) => ({ width: recipe.slot[2] * width, height: recipe.slot[3] * height }));
    return slots.length === 0 ? undefined : slots.reduce((small, slot) => slot.width * slot.height < small.width * small.height ? slot : small);
};

/** The fields of a widget its style does not draw, by field name: kept, and shown inactive. */
export const inactive_fields = (sheet: KindSheet, widget: GaugeInstance): string[] => {
    const inactive: string[] = [];
    const has_part = (test: (part: string) => boolean): boolean => sheet.parts.some(test);
    if (!sheet.takes_thresholds) {
        inactive.push("warn_lo", "warn_hi");
    }
    if (!sheet.takes_origin_target) {
        inactive.push("target", "origin");
    }
    if (!sheet.variants.includes(widget.variant)) {
        inactive.push("variant");
    }
    if (!has_part((part) => part.includes("peak"))) {
        inactive.push("show_peak");
    }
    if (widget.kind === "number" && !has_part((part) => part.startsWith("level"))) {
        inactive.push("show_level_bar");
    }
    if (!has_part((part) => part.endsWith("label"))) {
        inactive.push("show_label");
    }
    if (widget.kind === "xy" && !has_part((part) => part === "reference_run")) {
        inactive.push("reference_run");
    }
    return inactive;
};

const view_and_widget_of = (document: DisplayDocument, path: string): { view_id: string | null; widget_ids: string[] } => {
    const match = /^\/views\/(\d+)(?:\/widgets\/(\d+))?/u.exec(path);
    if (match?.[1] === undefined) {
        return { view_id: null, widget_ids: [] };
    }
    const view = document.views[Number(match[1])];
    const widget = match[2] === undefined ? undefined : view?.widgets[Number(match[2])];
    return { view_id: view?.id ?? null, widget_ids: widget === undefined ? [] : [widget.id] };
};

/** A widget as the messages name it: its gauge's type, or its kind, and its label (`names.ts`). */
const name_of = (catalogue: GaugeCatalogue, widget: GaugeInstance): string => gauge_name(catalogue, widget);

const badge_zone_of = (rules: DesignRules): Circle | null => {
    const zone = rules.layout.reserved_zones.find((candidate) => candidate["for"] === "degraded_badge" && candidate["shape"] === "circle");
    if (zone === undefined) {
        return null;
    }
    const { cx, cy, r } = zone as { cx?: unknown; cy?: unknown; r?: unknown };
    return typeof cx === "number" && typeof cy === "number" && typeof r === "number" ? { cx, cy, r } : null;
};

/**
 * Whether `inner` may overlap `outer`: `outer` is a dial or dual, `inner`'s bounds lie inside it,
 * and every content shape of `inner` stays within 0.36 of the dial's size from its centre.
 */
const overlap_allowed = (outer: GaugeInstance, inner: GaugeInstance, inner_shapes: readonly PanelShape[]): boolean => {
    if (outer.kind !== "dial" && outer.kind !== "dual") {
        return false;
    }
    if (!bounds_inside(inner.bounds, outer.bounds)) {
        return false;
    }
    const square = square_of(outer.bounds);
    const cx = square.x + square.width / 2;
    const cy = square.y + square.height / 2;
    return inner_shapes.every((shape) => farthest_distance(shape, cx, cy) <= ALLOWED_OVERLAP_RATIO * square.width + GEOMETRY_TOLERANCE_PX);
};

/** Every issue of the document, blocks first within each view, in the order views and widgets
 * appear. */
export const check_design = (document: DisplayDocument, context: DesignerContext): DesignIssue[] => {
    const issues: DesignIssue[] = [];
    const { rules } = context.catalogue;
    const styles_by_id = new Map(document.styles.map((style) => [style.id, style] as const));
    const signal_names = new Set(context.signals.map((signal) => signal.name));
    const safe = rules.layout.safe_circle;
    const badge = badge_zone_of(rules);
    const add = (severity: DesignSeverity, code: DesignIssueCode, view_id: string | null, widget_ids: readonly string[], message: string, where = ""): void => {
        issues.push({ severity, code, view_id, widget_ids, message, key: `${code}|${view_id ?? ""}|${widget_ids.join(",")}|${where}` });
    };
    const sheet_of = (style: GaugeStyle | undefined, kind: GaugeKind): KindSheet | undefined =>
        style === undefined ? undefined : context.styles.styles.find((sheet) => sheet.style_id === style.gauge_style)?.kinds[kind];

    // The validator's blocks: labels, scales, thresholds, columns and the limits.
    for (const issue of validate_display_document(document, { signals: context.signals }).issues) {
        const code = issue.severity === "error" ? BLOCKED_VALIDATION_CODES[issue.code] : undefined;
        if (code !== undefined) {
            const where = view_and_widget_of(document, issue.path);
            // Keyed by IDs, not indices, so a reordered layer is not a new issue.
            add("block", code, where.view_id, where.widget_ids, issue.message, issue.path.replace(/^\/views\/\d+(?:\/widgets\/\d+)?/u, ""));
        }
    }

    for (const view of document.views) {
        const placed = view.widgets.map((widget) => {
            const style = styles_by_id.get(widget.style_id);
            const sheet = GAUGE_KINDS.includes(widget.kind) ? sheet_of(style, widget.kind) : undefined;
            return { widget, style, sheet, shapes: sheet === undefined ? [] : content_shapes_of(sheet, widget) };
        });
        for (const { widget, style, sheet, shapes } of placed) {
            const ids = [widget.id];
            if (shapes.some((shape) => !shape_inside_circle(shape, safe))) {
                add("block", "OUTSIDE_SAFE_CIRCLE", view.id, ids,
                    `${name_of(context.catalogue, widget)} draws outside the round panel's safe circle (radius ${String(safe.r)} px from its centre). Move it in or make it smaller.`);
            }
            if (style !== undefined) {
                const minimum = min_size_of(context, widget, style.gauge_style);
                if (minimum !== null && (widget.bounds.width < minimum[0] || widget.bounds.height < minimum[1])) {
                    add("block", "BELOW_MIN_SIZE", view.id, ids,
                        `${name_of(context.catalogue, widget)} is ${String(widget.bounds.width)} × ${String(widget.bounds.height)} px; ${style.gauge_style} draws it at ${String(minimum[0])} × ${String(minimum[1])} px or more.`);
                }
            }
            if (sheet !== undefined) {
                const designed = designed_size(context.catalogue, widget);
                const dropped = dropped_parts(sheet, widget, designed);
                if (dropped.length > 0) {
                    add("warn", "SIZE_STEP", view.id, ids, `${name_of(context.catalogue, widget)} is ${designed === undefined ? "too small for its full size step" : "smaller than its type draws it"} and drops: ${dropped.join(", ")}.`);
                }
            }
            if (badge !== null && shapes.some((shape) => shape_gap(shape, { shape: "circle", ...badge }) < 0)) {
                add("warn", "BADGE_ZONE", view.id, ids,
                    `${name_of(context.catalogue, widget)} reaches into the degraded badge's zone at the bottom of the face; the badge is drawn on top of it when it shows.`);
            }
            widget.channels.forEach((channel, index) => {
                if (channel.signal_name !== "" && !signal_names.has(channel.signal_name)) {
                    add("warn", "PROPOSED_SIGNAL", view.id, ids,
                        `${name_of(context.catalogue, widget)}: '${channel.signal_name}' is not in this dictionary; the gauge shows unavailable until the dictionary carries it.`, String(index));
                }
            });
            const palette = style === undefined ? undefined : palette_sheet_of(context.styles, style.palette_id);
            const run_in_single_hue = widget.kind === "dual" || (widget.kind === "xy" && widget.reference_run.length > 0);
            if (palette !== undefined && run_in_single_hue && palette_is_single_hue(rules, palette)) {
                add("warn", "SINGLE_HUE", view.id, ids, widget.kind === "dual"
                    ? `${name_of(context.catalogue, widget)}: ${palette.name} is single-hue, so the two arcs differ only in lightness.`
                    : `${name_of(context.catalogue, widget)}: ${palette.name} is single-hue, so the reference run differs from the live trace only in lightness.`);
            }
        }
        for (let left = 0; left < placed.length; left++) {
            for (let right = left + 1; right < placed.length; right++) {
                const a = placed[left]!;
                const b = placed[right]!;
                if (a.shapes.length === 0 || b.shapes.length === 0) {
                    continue;
                }
                const gap = Math.min(...a.shapes.flatMap((shape) => b.shapes.map((other) => shape_gap(shape, other))));
                const overlapping = a.shapes.some((shape) => b.shapes.some((other) => shapes_overlap(shape, other)));
                if (overlapping) {
                    if (!overlap_allowed(a.widget, b.widget, b.shapes) && !overlap_allowed(b.widget, a.widget, a.shapes)) {
                        add("warn", "OVERLAP", view.id, [a.widget.id, b.widget.id],
                            `${name_of(context.catalogue, a.widget)} and ${name_of(context.catalogue, b.widget)} overlap. Only a widget inside a dial's centre (within ${String(ALLOWED_OVERLAP_RATIO)} of its size) may.`);
                    }
                } else if (gap < rules.layout.min_gap_px) {
                    add("warn", "GAP_TOO_SMALL", view.id, [a.widget.id, b.widget.id],
                        `${name_of(context.catalogue, a.widget)} and ${name_of(context.catalogue, b.widget)} are ${gap.toFixed(1)} px apart; leave at least ${String(rules.layout.min_gap_px)} px.`);
                }
            }
        }
    }

    // The palettes the widgets use.
    const used = new Set(document.views.flatMap((view) => view.widgets.map((widget) => widget.style_id)));
    for (const style of document.styles) {
        if (!used.has(style.id)) {
            continue;
        }
        const widget_ids = document.views.flatMap((view) => view.widgets.filter((widget) => widget.style_id === style.id).map((widget) => widget.id));
        if (style.light_face) {
            add("warn", "LIGHT_PALETTE", null, widget_ids,
                `${style.name} has a light face: it glares at night, and the Gauge caps its brightness.`, style.id);
        }
        const palette = palette_sheet_of(context.styles, style.palette_id);
        if (palette !== undefined && palette.home_style !== style.gauge_style) {
            add("warn", "BORROWED_PALETTE", null, widget_ids,
                `${style.name}: ${palette.name} is ${palette.home_style}'s palette, not tuned for ${style.gauge_style}.`, style.id);
        }
    }

    return issues.sort((left, right) => (left.severity === right.severity ? 0 : left.severity === "block" ? -1 : 1));
};

/** A validator error with no code of the designer's own: still a block, listed as it is. */
export interface ValidationError {
    /** The view its path names, or null for the whole layout. */
    view_id: string | null;
    /** The widget its path names, if any. */
    widget_ids: readonly string[];
    message: string;
}

/** The validator's errors that check_design does not turn into issues, each with the view and
 * widget its path names, so the Issues panel can select the gauge. */
export const other_validation_errors = (document: DisplayDocument, context: DesignerContext): ValidationError[] =>
    validate_display_document(document, { signals: context.signals }).issues
        .filter((issue) => issue.severity === "error" && BLOCKED_VALIDATION_CODES[issue.code] === undefined)
        .map((issue) => ({ ...view_and_widget_of(document, issue.path), message: issue.message }));

/** The block issues of `after` that `before` did not have, by key. */
export const new_blocks = (before: readonly DesignIssue[], after: readonly DesignIssue[]): DesignIssue[] => {
    const known = new Set(before.filter((issue) => issue.severity === "block").map((issue) => issue.key));
    return after.filter((issue) => issue.severity === "block" && !known.has(issue.key));
};
