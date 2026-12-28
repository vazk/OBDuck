// The gauge catalogue: `schema/gauge_catalogue/types.json` and `design_rules.json`, typed (D-100).
//
// `types.json` holds the unit table (each quantity's dictionary unit and its unit options, each a
// gain and an offset), the presets (a scale, decimals, dirty epsilon, thresholds, target and
// origin per quantity and unit), and the fourteen gauge types with the widgets each builds.
// `design_rules.json` holds the editor's limits, what each kind lets the user adjust, and the
// layout rules. `parse_gauge_catalogue()` reads both from their JSON and refuses one that does not
// hold together: a preset of an unknown quantity, a unit option the display table lacks, a type
// channel whose preset is for another quantity, a recipe naming a channel the type does not have.
// It is pure and imports no file system, so the renderer can take the catalogue as data;
// `load.ts` reads the files in the main process and in tests.
//
// The catalogue is authoring data. Quantity, preset, type and palette names never reach a Gauge:
// a channel built from them carries only its source unit, display unit, gain, offset and scale.

import {
    is_display_unit_id,
    is_gauge_kind,
    WIDGET_FLAG_NAMES,
    type DisplayUnitId,
    type GaugeKind,
    type WidgetFlagName
} from "../domain/gauge_enums";
import type { GaugeChannel, GaugeInstance, PixelBounds, WidgetFlags } from "../domain/model";

/** One way to show a quantity: its display unit, the text a preview shows, and the conversion
 * from the quantity's dictionary unit. */
export interface UnitOption {
    unit: DisplayUnitId;
    text: string;
    gain: number;
    offset: number;
    note: string | null;
}

/** A catalogue quantity: a dictionary unit and the units it can be shown in. The dictionary knows
 * units, not quantities: `pressure_boost` and `pressure_fluid` both take `kPa`. */
export interface Quantity {
    id: string;
    dictionary_unit: string;
    /** A unit the dictionary does not use yet. */
    proposed_unit: boolean;
    options: readonly UnitOption[];
}

/** A preset's values for one unit, in that display unit. */
export interface PresetValues {
    minimum: number;
    maximum: number;
    decimals: number;
    dirty_epsilon: number;
    warn_lo: number | null;
    warn_hi: number | null;
    target: number | null;
    origin: number | null;
}

export interface Preset {
    id: string;
    quantity: string;
    by_unit: Readonly<Partial<Record<DisplayUnitId, PresetValues>>>;
}

/** A channel a gauge type asks for. */
export interface TypeChannel {
    role: string;
    value_type: "f32" | "bool";
    quantity: string;
    source_unit: string;
    example_signal: string;
    /** The example signal is not in the current dictionary. */
    proposed: boolean;
    preset: string | null;
}

/** One widget of a type: a slot in the type's square, as fractions of its side, and the type
 * channels it shows, in order. */
export interface RecipeWidget {
    kind: GaugeKind;
    variant: number;
    flags: readonly WidgetFlagName[];
    param: number;
    slot: readonly [number, number, number, number];
    channels: readonly number[];
}

export interface GaugeType {
    type_id: string;
    name: string;
    purpose: string;
    recipe: readonly RecipeWidget[];
    /** Recipes a style replaces the default with, by style (`recipe_needle_dial` is
     * `needle_dial`'s). */
    recipe_by_style: Readonly<Record<string, readonly RecipeWidget[]>>;
    channels: readonly TypeChannel[];
    min_size_px: readonly [number, number];
    runs_on_current_dictionary: boolean;
}

export interface DesignRules {
    limits: {
        widgets_per_view: number;
        views: number;
        channels_per_view: number;
        channels_per_widget: number;
        styles_per_bundle: number;
        label_max_chars: number;
        value_max_chars: number;
    };
    /** Per kind, what the user may adjust, as the file words it. */
    adjustable_by_kind: Readonly<Record<GaugeKind, Readonly<Record<string, unknown>>>>;
    thresholds_not_offered_on: readonly GaugeKind[];
    origin_and_target_offered_on: readonly GaugeKind[];
    layout: {
        snap_px: number;
        safe_circle: { cx: number; cy: number; r: number };
        min_gap_px: number;
        reserved_zones: readonly Readonly<Record<string, unknown>>[];
    };
    style_exceptions: Readonly<Record<string, readonly string[]>>;
    toolbox: {
        order: readonly string[];
        default_size_px: Readonly<Record<string, readonly [number, number]>>;
        custom_kinds: readonly GaugeKind[];
    };
}

export interface GaugeCatalogue {
    quantities: readonly Quantity[];
    presets: readonly Preset[];
    types: readonly GaugeType[];
    rules: DesignRules;
}

/** The catalogue's JSON does not hold together. */
export class CatalogueError extends Error {}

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

const optional_number_at = (value: Json, path: string): number | null => value === undefined || value === null ? null : number_at(value, path);

const kind_at = (value: Json, path: string): GaugeKind => {
    const text = string_at(value, path);
    return is_gauge_kind(text) ? text : fail(path, `'${text}' is not a widget kind`);
};

const pair_at = (value: Json, path: string): [number, number] => {
    const items = array_at(value, path);
    return items.length === 2 ? [number_at(items[0], `${path}[0]`), number_at(items[1], `${path}[1]`)] : fail(path, "not two numbers");
};

const flags_at = (value: Json, path: string): WidgetFlagName[] =>
    array_at(value, path).map((flag, index) => {
        const name = string_at(flag, `${path}[${String(index)}]`);
        return (WIDGET_FLAG_NAMES as readonly string[]).includes(name) ? name as WidgetFlagName : fail(`${path}[${String(index)}]`, `'${name}' is not a widget flag`);
    });

const parse_quantity = (id: string, value: Json, path: string): Quantity => {
    const fields = object_at(value, path);
    const options = object_at(fields["options"], `${path}.options`);
    return {
        id,
        dictionary_unit: string_at(fields["dictionary_unit"], `${path}.dictionary_unit`),
        proposed_unit: fields["proposed_unit"] === undefined ? false : boolean_at(fields["proposed_unit"], `${path}.proposed_unit`),
        options: Object.entries(options).map(([unit, option]) => {
            const at = `${path}.options.${unit}`;
            const entry = object_at(option, at);
            if (!is_display_unit_id(unit)) {
                fail(at, `'${unit}' has no DisplayUnit value`);
            }
            return {
                unit: unit as DisplayUnitId,
                text: string_at(entry["text"], `${at}.text`),
                gain: number_at(entry["gain"], `${at}.gain`),
                offset: number_at(entry["offset"], `${at}.offset`),
                note: entry["note"] === undefined ? null : string_at(entry["note"], `${at}.note`)
            };
        })
    };
};

const parse_preset_values = (value: Json, path: string): PresetValues => {
    const fields = object_at(value, path);
    return {
        minimum: number_at(fields["min"], `${path}.min`),
        maximum: number_at(fields["max"], `${path}.max`),
        decimals: number_at(fields["decimals"], `${path}.decimals`),
        dirty_epsilon: number_at(fields["dirty_epsilon"], `${path}.dirty_epsilon`),
        warn_lo: optional_number_at(fields["warn_lo"], `${path}.warn_lo`),
        warn_hi: optional_number_at(fields["warn_hi"], `${path}.warn_hi`),
        target: optional_number_at(fields["target"], `${path}.target`),
        origin: optional_number_at(fields["origin"], `${path}.origin`)
    };
};

const parse_recipe_widget = (value: Json, path: string, all_channels: number[]): RecipeWidget => {
    const fields = object_at(value, path);
    const slot = fields["slot"] === undefined ? [0, 0, 1, 1] : array_at(fields["slot"], `${path}.slot`).map((item, index) => number_at(item, `${path}.slot[${String(index)}]`));
    if (slot.length !== 4) {
        fail(`${path}.slot`, "not four numbers");
    }
    return {
        kind: kind_at(fields["kind"], `${path}.kind`),
        variant: fields["variant"] === undefined ? 0 : number_at(fields["variant"], `${path}.variant`),
        flags: flags_at(fields["flags"] ?? [], `${path}.flags`),
        param: fields["param"] === undefined ? 0 : number_at(fields["param"], `${path}.param`),
        slot: slot as unknown as readonly [number, number, number, number],
        // A recipe widget shows the one channel it names; a type built as one widget shows all.
        channels: fields["channel"] === undefined ? all_channels : [number_at(fields["channel"], `${path}.channel`)]
    };
};

const parse_type = (value: Json, path: string): GaugeType => {
    const fields = object_at(value, path);
    const channels = array_at(fields["channels"], `${path}.channels`).map((channel, index): TypeChannel => {
        const at = `${path}.channels[${String(index)}]`;
        const entry = object_at(channel, at);
        const value_type = string_at(entry["value_type"], `${at}.value_type`);
        return {
            role: string_at(entry["role"], `${at}.role`),
            value_type: value_type === "bool" || value_type === "f32" ? value_type : fail(`${at}.value_type`, `'${value_type}'`),
            quantity: string_at(entry["quantity"], `${at}.quantity`),
            source_unit: string_at(entry["source_unit"], `${at}.source_unit`),
            example_signal: string_at(entry["example_signal"], `${at}.example_signal`),
            proposed: boolean_at(entry["proposed"], `${at}.proposed`),
            preset: entry["preset"] === null ? null : string_at(entry["preset"], `${at}.preset`)
        };
    });
    const all_channels = channels.map((_, index) => index);
    const built_as = object_at(fields["built_as"], `${path}.built_as`);
    const recipe = built_as["recipe"] === undefined
        ? [parse_recipe_widget(built_as, `${path}.built_as`, all_channels)]
        : array_at(built_as["recipe"], `${path}.built_as.recipe`).map((item, index) =>
            parse_recipe_widget(item, `${path}.built_as.recipe[${String(index)}]`, all_channels));
    const recipe_by_style: Record<string, RecipeWidget[]> = {};
    for (const [key, items] of Object.entries(built_as)) {
        const match = /^recipe_(.+)$/u.exec(key);
        if (match?.[1] !== undefined) {
            recipe_by_style[match[1]] = array_at(items, `${path}.built_as.${key}`).map((item, index) =>
                parse_recipe_widget(item, `${path}.built_as.${key}[${String(index)}]`, all_channels));
        }
    }
    return {
        type_id: string_at(fields["type_id"], `${path}.type_id`),
        name: string_at(fields["name"], `${path}.name`),
        purpose: string_at(fields["purpose"], `${path}.purpose`),
        recipe,
        recipe_by_style,
        channels,
        min_size_px: pair_at(fields["min_size_px"], `${path}.min_size_px`),
        runs_on_current_dictionary: boolean_at(fields["runs_on_current_dictionary"], `${path}.runs_on_current_dictionary`)
    };
};

const parse_rules = (value: Json): DesignRules => {
    const fields = object_at(value, "design_rules");
    const limits = object_at(fields["limits"], "design_rules.limits");
    const field_rules = object_at(fields["field_rules"], "design_rules.field_rules");
    const layout = object_at(fields["layout_rules"], "design_rules.layout_rules");
    const circle = object_at(layout["safe_circle"], "design_rules.layout_rules.safe_circle");
    const toolbox = object_at(fields["toolbox"], "design_rules.toolbox");
    const adjustable = object_at(fields["adjustable_by_kind"], "design_rules.adjustable_by_kind");
    const kinds = (items: Json, path: string): GaugeKind[] => array_at(items, path).map((item, index) => kind_at(item, `${path}[${String(index)}]`));
    return {
        limits: {
            widgets_per_view: number_at(limits["widgets_per_view"], "limits.widgets_per_view"),
            views: number_at(limits["views"], "limits.views"),
            channels_per_view: number_at(limits["channels_per_view"], "limits.channels_per_view"),
            channels_per_widget: number_at(limits["channels_per_widget"], "limits.channels_per_widget"),
            styles_per_bundle: number_at(limits["styles_per_bundle"], "limits.styles_per_bundle"),
            label_max_chars: number_at(limits["label_max_chars"], "limits.label_max_chars"),
            value_max_chars: number_at(limits["value_max_chars"], "limits.value_max_chars")
        },
        adjustable_by_kind: Object.fromEntries(Object.entries(adjustable).map(([kind, entry]) =>
            [kind_at(kind, "adjustable_by_kind"), object_at(entry, `adjustable_by_kind.${kind}`)])) as DesignRules["adjustable_by_kind"],
        thresholds_not_offered_on: kinds(field_rules["thresholds_not_offered_on"], "field_rules.thresholds_not_offered_on"),
        origin_and_target_offered_on: kinds(field_rules["origin_and_target_offered_on"], "field_rules.origin_and_target_offered_on"),
        layout: {
            snap_px: number_at(layout["snap_px"], "layout_rules.snap_px"),
            safe_circle: {
                cx: number_at(circle["cx"], "safe_circle.cx"),
                cy: number_at(circle["cy"], "safe_circle.cy"),
                r: number_at(circle["r"], "safe_circle.r")
            },
            min_gap_px: number_at(layout["min_gap_px"], "layout_rules.min_gap_px"),
            reserved_zones: array_at(layout["reserved_zones"], "layout_rules.reserved_zones").map((zone, index) => object_at(zone, `reserved_zones[${String(index)}]`))
        },
        style_exceptions: Object.fromEntries(Object.entries(object_at(fields["style_exceptions"], "design_rules.style_exceptions")).map(([style, notes]) =>
            [style, array_at(notes, `style_exceptions.${style}`).map((note, index) => string_at(note, `style_exceptions.${style}[${String(index)}]`))])),
        toolbox: {
            order: array_at(toolbox["order"], "toolbox.order").map((item, index) => string_at(item, `toolbox.order[${String(index)}]`)),
            default_size_px: Object.fromEntries(Object.entries(object_at(toolbox["default_size_px"], "toolbox.default_size_px")).map(([type_id, size]) =>
                [type_id, pair_at(size, `toolbox.default_size_px.${type_id}`)])),
            custom_kinds: kinds(toolbox["custom_kinds"], "toolbox.custom_kinds")
        }
    };
};

/** The catalogue from `types.json` and `design_rules.json`. Throws `CatalogueError` naming the
 * first thing that does not hold together. */
export const parse_gauge_catalogue = (types_json: Json, rules_json: Json): GaugeCatalogue => {
    const types_file = object_at(types_json, "types");
    const quantities = Object.entries(object_at(types_file["units"], "types.units"))
        .map(([id, value]) => parse_quantity(id, value, `types.units.${id}`));
    const quantity_by_id = new Map(quantities.map((quantity) => [quantity.id, quantity] as const));
    const presets = Object.entries(object_at(types_file["presets"], "types.presets")).map(([id, value]): Preset => {
        const path = `types.presets.${id}`;
        const fields = object_at(value, path);
        const quantity = quantity_by_id.get(string_at(fields["quantity"], `${path}.quantity`)) ?? fail(`${path}.quantity`, "is not a quantity");
        const by_unit: Partial<Record<DisplayUnitId, PresetValues>> = {};
        for (const [unit, values] of Object.entries(object_at(fields["by_unit"], `${path}.by_unit`))) {
            if (!quantity.options.some((option) => option.unit === unit)) {
                fail(`${path}.by_unit.${unit}`, `is not a unit option of ${quantity.id}`);
            }
            by_unit[unit as DisplayUnitId] = parse_preset_values(values, `${path}.by_unit.${unit}`);
        }
        return { id, quantity: quantity.id, by_unit };
    });
    const preset_by_id = new Map(presets.map((preset) => [preset.id, preset] as const));
    const types = array_at(types_file["types"], "types.types").map((value, index) => parse_type(value, `types.types[${String(index)}]`));
    for (const type of types) {
        type.channels.forEach((channel, index) => {
            const at = `${type.type_id}.channels[${String(index)}]`;
            const quantity = quantity_by_id.get(channel.quantity) ?? fail(at, `quantity '${channel.quantity}' is not in the unit table`);
            if (quantity.dictionary_unit !== channel.source_unit) {
                fail(at, `source unit '${channel.source_unit}' is not ${quantity.id}'s dictionary unit '${quantity.dictionary_unit}'`);
            }
            if (channel.preset !== null && preset_by_id.get(channel.preset)?.quantity !== channel.quantity) {
                fail(at, `preset '${channel.preset}' is not a preset of ${channel.quantity}`);
            }
        });
        for (const recipe of [type.recipe, ...Object.values(type.recipe_by_style)]) {
            for (const widget of recipe) {
                if (widget.channels.some((index) => type.channels[index] === undefined)) {
                    fail(type.type_id, `a recipe widget names a channel the type does not have`);
                }
            }
        }
    }
    return { quantities, presets, types, rules: parse_rules(rules_json) };
};

const find = <T>(items: readonly T[], matches: (item: T) => boolean, what: string): T =>
    items.find(matches) ?? fail("catalogue", `no ${what}`);

/** A quantity by its ID. */
export const quantity_of = (catalogue: GaugeCatalogue, id: string): Quantity =>
    find(catalogue.quantities, (quantity) => quantity.id === id, `quantity '${id}'`);

/** A gauge type by its ID. */
export const gauge_type_of = (catalogue: GaugeCatalogue, type_id: string): GaugeType =>
    find(catalogue.types, (type) => type.type_id === type_id, `gauge type '${type_id}'`);

const takes_thresholds = (kind: GaugeKind, channel_index: number): boolean =>
    kind !== "lamp" && kind !== "gforce" && (kind !== "columns" || channel_index === 0);

const takes_target = (kind: GaugeKind): boolean => kind === "dial" || kind === "bar" || kind === "dual";

/**
 * Channel `channel_index` of a `kind` widget, for a type channel shown in `unit`: the unit's
 * conversion from the quantity's dictionary unit, and its preset's scale, filled only with the
 * fields the kind takes (EDITOR_NOTES: origin and target on dial, bar and dual; thresholds on
 * every kind but lamp and gforce, and on a columns widget's channel 0). A lamp channel is a
 * signal and a label. `unit` defaults to the quantity's first option.
 */
export const channel_for = (
    catalogue: GaugeCatalogue,
    kind: GaugeKind,
    channel_index: number,
    type_channel: TypeChannel,
    options: { label: string; signal_name?: string; unit?: DisplayUnitId }
): GaugeChannel => {
    const signal_name = options.signal_name ?? type_channel.example_signal;
    if (kind === "lamp" || type_channel.value_type === "bool") {
        return {
            label: options.label, signal_name, source_unit: type_channel.source_unit, unit: null, gain: 1, offset: 0,
            scale: { minimum: 0, maximum: 1, decimals: 0, dirty_epsilon: 0 }, warn_lo: null, warn_hi: null, target: null, origin: null
        };
    }
    const quantity = quantity_of(catalogue, type_channel.quantity);
    const option = options.unit === undefined
        ? find(quantity.options, () => true, `unit option of ${quantity.id}`)
        : find(quantity.options, (candidate) => candidate.unit === options.unit, `unit '${String(options.unit)}' of ${quantity.id}`);
    const preset = type_channel.preset === null ? undefined : catalogue.presets.find((candidate) => candidate.id === type_channel.preset);
    const values = preset?.by_unit[option.unit];
    const thresholds = takes_thresholds(kind, channel_index);
    const targets = takes_target(kind);
    return {
        label: options.label,
        signal_name,
        source_unit: quantity.dictionary_unit,
        unit: option.unit,
        gain: option.gain,
        offset: option.offset,
        scale: values === undefined
            ? { minimum: 0, maximum: 100, decimals: 0, dirty_epsilon: 1 }
            : { minimum: values.minimum, maximum: values.maximum, decimals: values.decimals, dirty_epsilon: values.dirty_epsilon },
        warn_lo: thresholds ? values?.warn_lo ?? null : null,
        warn_hi: thresholds ? values?.warn_hi ?? null : null,
        target: targets ? values?.target ?? null : null,
        origin: targets ? values?.origin ?? null : null
    };
};

const flags_of_names = (names: readonly WidgetFlagName[]): WidgetFlags => ({
    show_value: names.includes("show_value"),
    show_label: names.includes("show_label"),
    show_peak: names.includes("show_peak"),
    show_level_bar: names.includes("show_level_bar")
});

/** A label from a type channel's role, in the 15 printable ASCII characters a Gauge takes. */
const label_of_role = (role: string): string => role.toUpperCase().replace(/[^\x20-\x7e]/gu, "").slice(0, 15);

/**
 * The widgets a gauge type builds in `area` (EDITOR_NOTES, the first step): each recipe widget
 * at its slot, with the type's flags, variant and param, and its channels filled from their
 * presets in each quantity's first unit, bound to the type's example signals. `style` picks a
 * style's own recipe where the type has one. IDs are `<id_prefix>-<n>`.
 */
export const widgets_for_type = (
    catalogue: GaugeCatalogue,
    type: GaugeType,
    options: { id_prefix: string; style_id: string; area: PixelBounds; gauge_style?: string }
): GaugeInstance[] => {
    const recipe = (options.gauge_style === undefined ? undefined : type.recipe_by_style[options.gauge_style]) ?? type.recipe;
    const { area } = options;
    return recipe.map((widget, index) => {
        const [x, y, width, height] = widget.slot;
        return {
            id: `${options.id_prefix}-${String(index + 1)}`,
            kind: widget.kind,
            style_id: options.style_id,
            bounds: {
                x: area.x + Math.round(x * area.width),
                y: area.y + Math.round(y * area.height),
                width: Math.max(1, Math.round(width * area.width)),
                height: Math.max(1, Math.round(height * area.height))
            },
            variant: widget.variant,
            flags: flags_of_names(widget.flags),
            param: widget.param,
            channels: widget.channels.map((channel_index, position) => {
                const type_channel = type.channels[channel_index]!;
                return channel_for(catalogue, widget.kind, position, type_channel, { label: label_of_role(type_channel.role) });
            }),
            reference_run: [],
            type_ref: type.type_id
        };
    });
};
