// A catalogue example screen as a document: `schema/gauge_catalogue/screens/**/*.json` (D-100).
//
// An example screen is the design package's notation for one layout: its styles name a style,
// palette and font and give the seven roles as hex, and its widgets give their bounds as
// [x, y, width, height], their flags as names, and their channels with `signal`, `min` and `max`
// where a document says `signal_name` and `scale`. A lamp channel's numbers are null. This turns
// one into an `obduck/display-document/v2`, one view per screen view. It is pure: the caller reads
// the file.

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
import { CatalogueError } from "./gauge_catalogue";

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
}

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
