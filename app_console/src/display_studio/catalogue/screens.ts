// A catalogue example screen as a document: `schema/gauge_catalogue/screens/**/*.json` (D-100).
//
// An example screen is the design package's notation for one layout: its styles name a style,
// palette and font and give the seven roles as hex, and its widgets give their bounds as
// [x, y, width, height], their flags as names, and their channels with `signal`, `min` and `max`
// where a document says `signal_name` and `scale`. A lamp channel's numbers are null. This turns
// one into an `obduck/display-document/v2`, one view per screen view. It is pure: the caller reads
// the file.
//
// A screen names each widget's type in `type_ref` but not which widgets make up one gauge. Given
// the catalogue, the gauges are worked back from the types' recipes: a widget of a type built as
// one widget is a gauge of its own; the widgets of a recipe type that the recipe places, each at
// its slot of one area, are one gauge. Each gets a `type_group`, so it loads as a predefined gauge
// rather than as customised widgets. A widget no recipe places stays customised.

import { BUILT_IN_GAUGE_STYLES } from "../domain/defaults";
import {
    is_display_unit_id,
    is_gauge_kind,
    is_gauge_style_id,
    is_value_font_id,
    WIDGET_FLAG_NAMES,
    type WidgetFlagName
} from "../domain/gauge_enums";
import {
    DISPLAY_DOCUMENT_FORMAT,
    type DisplayDocument,
    type GaugeChannel,
    type GaugeColors,
    type GaugeInstance,
    type GaugeStyle
} from "../domain/model";
import type { DisplayProfileId } from "../domain/profiles";
import { CatalogueError, type GaugeCatalogue, type GaugeType, type RecipeWidget } from "./gauge_catalogue";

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
const optional_number_at = (value: Json, path: string): number | null => value === undefined || value === null ? null : number_at(value, path);

const ROLES: readonly [keyof GaugeColors, string][] = [
    ["background_rgb", "background"],
    ["foreground_rgb", "foreground"],
    ["accent_rgb", "accent"],
    ["muted_rgb", "muted"],
    ["warning_rgb", "warning"],
    ["track_rgb", "track"],
    ["accent2_rgb", "accent2"]
];

const rgb_at = (value: Json, path: string): number => {
    const text = string_at(value, path);
    return /^#[0-9A-Fa-f]{6}$/u.test(text) ? Number.parseInt(text.slice(1), 16) : fail(path, `'${text}' is not #RRGGBB`);
};

/** Whether a palette has a light face. An example screen does not say; the built-in palettes
 * know theirs, and any other is taken as dark. */
const default_light_face = (gauge_style: string, palette_id: string): boolean =>
    BUILT_IN_GAUGE_STYLES.some((style) => style.gauge_style === gauge_style && style.palette_id === palette_id && style.light_face);

export interface ScreenDocumentOptions {
    id: string;
    name: string;
    display_profile_id: DisplayProfileId;
    /** Whether a style's palette has a light face; the built-in palettes' by default. */
    light_face?: (gauge_style: string, palette_id: string) => boolean;
    /** The catalogue whose recipes the gauges are worked back from; without it no widget is part
     * of a predefined gauge. */
    catalogue?: Pick<GaugeCatalogue, "types">;
}

/** How far, in pixels, a widget may sit from its slot: the screens round each slot to whole pixels. */
const SLOT_TOLERANCE_PX = 1;

const same_flags = (widget: GaugeInstance, recipe: RecipeWidget): boolean =>
    (["show_value", "show_label", "show_peak", "show_level_bar"] as const).every((flag) => widget.flags[flag] === recipe.flags.includes(flag));

/** Whether the widget is what the recipe item builds: its kind, variant, flags and param. */
const built_by = (widget: GaugeInstance, recipe: RecipeWidget): boolean =>
    widget.kind === recipe.kind && widget.variant === recipe.variant && widget.param === recipe.param && same_flags(widget, recipe);

/** The slot placed in `area`, rounded as the designer places it. */
const slot_in = (area: { x: number; y: number; width: number; height: number }, slot: RecipeWidget["slot"]): GaugeInstance["bounds"] => ({
    x: area.x + Math.round(slot[0] * area.width),
    y: area.y + Math.round(slot[1] * area.height),
    width: Math.max(1, Math.round(slot[2] * area.width)),
    height: Math.max(1, Math.round(slot[3] * area.height))
});

const near = (left: GaugeInstance["bounds"], right: GaugeInstance["bounds"]): boolean =>
    Math.abs(left.x - right.x) <= SLOT_TOLERANCE_PX && Math.abs(left.y - right.y) <= SLOT_TOLERANCE_PX &&
    Math.abs(left.width - right.width) <= SLOT_TOLERANCE_PX && Math.abs(left.height - right.height) <= SLOT_TOLERANCE_PX;

/**
 * The widgets of `free` that one placement of `recipe` builds, in the recipe's order, with item
 * `at` anchored on `anchor`: the area is worked back from the anchor and its slot, and every other
 * item must find a widget it builds at its slot of that area. Null when the recipe does not place
 * them all.
 */
const placed_by = (recipe: readonly RecipeWidget[], at: number, anchor: GaugeInstance, free: readonly GaugeInstance[]): GaugeInstance[] | null => {
    const own = recipe[at];
    if (own === undefined || !built_by(anchor, own)) {
        return null;
    }
    const width = anchor.bounds.width / own.slot[2];
    const height = anchor.bounds.height / own.slot[3];
    const area = { x: anchor.bounds.x - own.slot[0] * width, y: anchor.bounds.y - own.slot[1] * height, width, height };
    const members: GaugeInstance[] = [];
    for (const [index, item] of recipe.entries()) {
        const bounds = slot_in(area, item.slot);
        const member = index === at
            ? anchor
            : free.find((widget) => widget !== anchor && !members.includes(widget) && built_by(widget, item) && near(widget.bounds, bounds));
        if (member === undefined) {
            return null;
        }
        members.push(member);
    }
    return members;
};

/** The view's widgets with a `type_group` on each that a recipe of its `type_ref` places. */
const with_type_groups = (widgets: GaugeInstance[], types: readonly GaugeType[], taken: Set<string>): GaugeInstance[] => {
    const groups = new Map<GaugeInstance, { id: string; type_channels: readonly number[] }>();
    const group_id = (type_id: string): string => {
        for (let number = 1; ; number++) {
            const candidate = `${type_id}-${String(number)}`;
            if (!taken.has(candidate)) {
                taken.add(candidate);
                return candidate;
            }
        }
    };
    for (const widget of widgets) {
        const type = widget.type_ref === undefined || groups.has(widget) ? undefined : types.find((candidate) => candidate.type_id === widget.type_ref);
        if (type === undefined) {
            continue;
        }
        const free = widgets.filter((candidate) => candidate.type_ref === type.type_id && !groups.has(candidate));
        // The widget may be any item of any of the type's recipes.
        for (const recipe of [type.recipe, ...Object.values(type.recipe_by_style)]) {
            const members = recipe.map((_, at) => placed_by(recipe, at, widget, free)).find((found) => found !== null);
            if (members !== undefined && members !== null) {
                const id = group_id(type.type_id);
                members.forEach((member, index) => groups.set(member, { id, type_channels: [...recipe[index]!.channels] }));
                break;
            }
        }
    }
    return widgets.map((widget) => {
        const group = groups.get(widget);
        return group === undefined ? widget : { ...widget, type_group: group };
    });
};

const parse_style = (value: Json, index: number, light_face: (gauge_style: string, palette_id: string) => boolean): GaugeStyle => {
    const path = `styles[${String(index)}]`;
    const fields = object_at(value, path);
    const gauge_style = string_at(fields["style_id"], `${path}.style_id`);
    const palette_id = string_at(fields["palette_id"], `${path}.palette_id`);
    const font_id = string_at(fields["font_id"], `${path}.font_id`);
    const roles = object_at(fields["roles"], `${path}.roles`);
    if (!is_gauge_style_id(gauge_style)) {
        fail(`${path}.style_id`, `'${gauge_style}' has no GaugeStyle value`);
    }
    if (!is_value_font_id(font_id)) {
        fail(`${path}.font_id`, `'${font_id}' has no ValueFont value`);
    }
    return {
        id: `style-${String(index)}`,
        name: `${gauge_style} · ${palette_id}`,
        gauge_style: gauge_style as GaugeStyle["gauge_style"],
        palette_id,
        font_id: font_id as GaugeStyle["font_id"],
        colors: Object.fromEntries(ROLES.map(([field, role]) => [field, rgb_at(roles[role], `${path}.roles.${role}`)])) as unknown as GaugeColors,
        light_face: light_face(gauge_style, palette_id)
    };
};

const parse_channel = (value: Json, path: string): GaugeChannel => {
    const fields = object_at(value, path);
    const unit = fields["unit"];
    if (unit !== null && (typeof unit !== "string" || !is_display_unit_id(unit))) {
        fail(`${path}.unit`, `'${String(unit)}' has no DisplayUnit value`);
    }
    return {
        label: string_at(fields["label"], `${path}.label`),
        signal_name: string_at(fields["signal"], `${path}.signal`),
        source_unit: string_at(fields["source_unit"], `${path}.source_unit`),
        unit: unit as GaugeChannel["unit"],
        // A lamp's numbers are null in the screen and never reach the wire.
        gain: optional_number_at(fields["gain"], `${path}.gain`) ?? 1,
        offset: optional_number_at(fields["offset"], `${path}.offset`) ?? 0,
        scale: {
            minimum: optional_number_at(fields["min"], `${path}.min`) ?? 0,
            maximum: optional_number_at(fields["max"], `${path}.max`) ?? 0,
            decimals: optional_number_at(fields["decimals"], `${path}.decimals`) ?? 0,
            dirty_epsilon: optional_number_at(fields["dirty_epsilon"], `${path}.dirty_epsilon`) ?? 0
        },
        warn_lo: optional_number_at(fields["warn_lo"], `${path}.warn_lo`),
        warn_hi: optional_number_at(fields["warn_hi"], `${path}.warn_hi`),
        target: optional_number_at(fields["target"], `${path}.target`),
        origin: optional_number_at(fields["origin"], `${path}.origin`)
    };
};

const parse_widget = (value: Json, path: string, id: string, styles: readonly GaugeStyle[]): GaugeInstance => {
    const fields = object_at(value, path);
    const kind = string_at(fields["kind"], `${path}.kind`);
    if (!is_gauge_kind(kind)) {
        fail(`${path}.kind`, `'${kind}' is not a widget kind`);
    }
    const style = styles[number_at(fields["style"], `${path}.style`)] ?? fail(`${path}.style`, "names no style of the screen");
    const bounds = array_at(fields["bounds"], `${path}.bounds`).map((item, index) => number_at(item, `${path}.bounds[${String(index)}]`));
    if (bounds.length !== 4) {
        fail(`${path}.bounds`, "not four numbers");
    }
    const names = array_at(fields["flags"] ?? [], `${path}.flags`).map((item, index) => {
        const name = string_at(item, `${path}.flags[${String(index)}]`);
        return (WIDGET_FLAG_NAMES as readonly string[]).includes(name) ? name as WidgetFlagName : fail(`${path}.flags[${String(index)}]`, `'${name}'`);
    });
    const type_ref = fields["type_ref"];
    return {
        id,
        kind: kind as GaugeInstance["kind"],
        style_id: style.id,
        bounds: { x: bounds[0]!, y: bounds[1]!, width: bounds[2]!, height: bounds[3]! },
        variant: optional_number_at(fields["variant"], `${path}.variant`) ?? 0,
        flags: {
            show_value: names.includes("show_value"),
            show_label: names.includes("show_label"),
            show_peak: names.includes("show_peak"),
            show_level_bar: names.includes("show_level_bar")
        },
        param: optional_number_at(fields["param"], `${path}.param`) ?? 0,
        channels: array_at(fields["channels"], `${path}.channels`).map((channel, index) => parse_channel(channel, `${path}.channels[${String(index)}]`)),
        reference_run: array_at(fields["reference_run"] ?? [], `${path}.reference_run`).map((point, index) => {
            const pair = array_at(point, `${path}.reference_run[${String(index)}]`);
            return { x: number_at(pair[0], `${path}.reference_run[${String(index)}][0]`), y: number_at(pair[1], `${path}.reference_run[${String(index)}][1]`) };
        }),
        ...(type_ref === undefined ? {} : { type_ref: string_at(type_ref, `${path}.type_ref`) })
    };
};

/** An example screen as a document. Throws `CatalogueError` for a screen that is not one. */
export const document_from_screen = (screen: Json, options: ScreenDocumentOptions): DisplayDocument => {
    const fields = object_at(screen, "screen");
    if (fields["format"] !== 2) {
        fail("screen.format", "an example screen is format 2");
    }
    const light_face = options.light_face ?? default_light_face;
    const styles = array_at(fields["styles"], "screen.styles").map((style, index) => parse_style(style, index, light_face));
    const views = array_at(fields["views"], "screen.views").map((value, view_index) => {
        const path = `views[${String(view_index)}]`;
        const view = object_at(value, path);
        return {
            id: `view-${String(view_index + 1)}`,
            name: string_at(view["name"], `${path}.name`),
            widgets: array_at(view["widgets"], `${path}.widgets`).map((widget, widget_index) =>
                parse_widget(widget, `${path}.widgets[${String(widget_index)}]`, `widget-${String(view_index + 1)}-${String(widget_index + 1)}`, styles))
        };
    });
    if (options.catalogue !== undefined) {
        const taken = new Set([...styles.map((style) => style.id), ...views.flatMap((view) => [view.id, ...view.widgets.map((widget) => widget.id)])]);
        for (const view of views) {
            view.widgets = with_type_groups(view.widgets, options.catalogue.types, taken);
        }
    }
    return {
        format: DISPLAY_DOCUMENT_FORMAT,
        revision: 1,
        id: options.id,
        name: options.name,
        display_profile_id: options.display_profile_id,
        default_view_id: views[0]?.id ?? "",
        follow_group: false,
        styles,
        views
    };
};
