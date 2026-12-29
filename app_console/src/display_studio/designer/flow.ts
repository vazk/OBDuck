// The designer's three steps, and its two modes (EDITOR_NOTES, "The basic flow" and "Two modes").
//
// 1. Style, gauge type and palette: `create_gauge()` builds a predefined type's widgets with the
//    type's flags and slots, in an area `placement.ts` chooses or at the toolbox's default size,
//    and `create_custom_widget()` one ordinary widget of a kind. `customise()` turns a predefined
//    gauge's widgets into ordinary widgets, keeping `type_ref`.
// 2. Measurement: `signal_choices()` lists the dictionary signals whose unit is the channel's
//    quantity's dictionary unit, and the proposed signals the catalogue names for that unit under
//    "Not in this dictionary". `apply_signal()` binds one.
// 3. Unit: `apply_unit()` writes `source_unit`, `unit`, `gain` and `offset`, and loads the unit's
//    preset into the fields the kind takes; `edited_fields()` says which of those the user had
//    changed, so the editor can ask first. The step is hidden for a quantity with one unit.
//
// A predefined gauge's type channel may be shown by more than one widget (the rim-ring recipe
// shows its rim twice); a measurement, unit, label, scale or threshold chosen for it is written to
// every widget of the gauge that shows it. On `columns` the unit, conversion and scale are written
// to every channel and the thresholds to channel 0.
//
// Every function is pure: it returns the widgets to write, and the editor session commits them.

import {
    channel_for,
    quantity_of,
    type GaugeCatalogue,
    type GaugeType,
    type Preset,
    type PresetValues,
    type Quantity,
    type RecipeWidget,
    type TypeChannel
} from "../catalogue/gauge_catalogue";
import { palette_sheet_of, style_sheet_of, type GaugeStyleBook } from "../catalogue/gauge_styles";
import type { DisplayUnitId, GaugeKind, GaugeStyleId } from "../domain/gauge_enums";
import {
    clone_widget,
    type DisplayDocument,
    type DisplayView,
    type GaugeChannel,
    type GaugeInstance,
    type GaugeStyle,
    type PixelBounds,
    type SignalCatalogEntry,
    type WidgetFlags
} from "../domain/model";
import { compiled_style_key } from "../domain/validation";
import { min_size_of, type DesignerContext } from "./design_check";

// --- quantities, presets and type channels ------------------------------------------------------

/** The catalogue type a widget was made from, when it names one the catalogue has. */
export const gauge_type_for = (catalogue: GaugeCatalogue, widget: Pick<GaugeInstance, "type_ref">): GaugeType | undefined =>
    widget.type_ref === undefined ? undefined : catalogue.types.find((type) => type.type_id === widget.type_ref);

/**
 * The type channel a widget's channel shows: the predefined gauge's mapping, or, for a customised
 * one, the channel at the same position of a type built as one widget of the same kind.
 */
export const type_channel_of = (catalogue: GaugeCatalogue, widget: GaugeInstance, channel_index: number): TypeChannel | undefined => {
    const type = gauge_type_for(catalogue, widget);
    if (type === undefined) {
        return undefined;
    }
    const mapped = widget.type_group?.type_channels[channel_index];
    if (mapped !== undefined) {
        return type.channels[mapped];
    }
    return type.recipe.length === 1 && type.recipe[0]!.kind === widget.kind ? type.channels[channel_index] : undefined;
};

const option_matches = (channel: GaugeChannel, quantity: Quantity): boolean =>
    quantity.options.some((option) => option.unit === channel.unit && option.gain === channel.gain && option.offset === channel.offset);

/**
 * The quantity a channel shows. The document has no quantity: it is a catalogue concept, grouping
 * unit options (EDITOR_NOTES). A lamp's is `boolean`. A channel of a type takes its type channel's
 * while the dictionary unit agrees; any other takes the quantity of its dictionary unit whose unit
 * option it uses, the first such when several do (`kPa` shown as `kPa` is both pressures').
 */
export const channel_quantity = (catalogue: GaugeCatalogue, widget: GaugeInstance, channel_index: number): Quantity | undefined => {
    if (widget.kind === "lamp") {
        return catalogue.quantities.find((quantity) => quantity.dictionary_unit === "bool");
    }
    const channel = widget.channels[channel_index];
    if (channel === undefined) {
        return undefined;
    }
    const type_channel = type_channel_of(catalogue, widget, channel_index);
    const typed = type_channel === undefined ? undefined : catalogue.quantities.find((quantity) => quantity.id === type_channel.quantity);
    if (typed !== undefined && typed.dictionary_unit === channel.source_unit) {
        return typed;
    }
    const candidates = catalogue.quantities.filter((quantity) => quantity.dictionary_unit === channel.source_unit && quantity.options.length > 0);
    return candidates.find((quantity) => option_matches(channel, quantity)) ?? candidates[0];
};

/** The quantities a channel of this kind can show: `boolean` for a lamp, every other for the rest. */
export const quantities_for_kind = (catalogue: GaugeCatalogue, kind: GaugeKind): Quantity[] =>
    catalogue.quantities.filter((quantity) => (kind === "lamp") === (quantity.dictionary_unit === "bool"));

/** Whether the unit step is shown: hidden for a quantity with one unit, and on a lamp. */
export const unit_step_shown = (quantity: Quantity | undefined): boolean => quantity !== undefined && quantity.options.length > 1;

/** The presets offered on a channel of this quantity, and only on one (field_rules.preset_quantity). */
export const presets_for_quantity = (catalogue: GaugeCatalogue, quantity_id: string): Preset[] =>
    catalogue.presets.filter((preset) => preset.quantity === quantity_id);

const preset_matches = (channel: GaugeChannel, values: PresetValues | undefined): boolean =>
    values !== undefined && values.minimum === channel.scale.minimum && values.maximum === channel.scale.maximum;

/**
 * The preset a channel follows: its type channel's, when it has one of this quantity; otherwise
 * the quantity's preset whose scale in the channel's unit is the channel's; otherwise the
 * quantity's first.
 */
export const channel_preset = (catalogue: GaugeCatalogue, widget: GaugeInstance, channel_index: number, quantity: Quantity): Preset | undefined => {
    const presets = presets_for_quantity(catalogue, quantity.id);
    const type_channel = type_channel_of(catalogue, widget, channel_index);
    const typed = presets.find((preset) => preset.id === type_channel?.preset);
    if (typed !== undefined) {
        return typed;
    }
    const channel = widget.channels[channel_index];
    const unit = channel?.unit ?? undefined;
    return (channel === undefined || unit === undefined ? undefined : presets.find((preset) => preset_matches(channel, preset.by_unit[unit]))) ?? presets[0];
};

// --- the fields a preset fills -----------------------------------------------------------------

export type PresetField = "minimum" | "maximum" | "decimals" | "dirty_epsilon" | "warn_lo" | "warn_hi" | "target" | "origin";

/** Thresholds on every kind but lamp and gforce, and on a columns widget's channel 0 only. */
export const takes_thresholds = (kind: GaugeKind, channel_index: number): boolean =>
    kind !== "lamp" && kind !== "gforce" && (kind !== "columns" || channel_index === 0);

/** Origin and target on dial, bar and dual. */
export const takes_origin_target = (kind: GaugeKind): boolean => kind === "dial" || kind === "bar" || kind === "dual";

/** The preset fields a channel of this kind takes (field_rules). A lamp takes none. */
export const preset_fields_for = (kind: GaugeKind, channel_index: number): PresetField[] => {
    if (kind === "lamp") {
        return [];
    }
    return [
        "minimum", "maximum", "decimals", "dirty_epsilon",
        ...(takes_thresholds(kind, channel_index) ? ["warn_lo", "warn_hi"] as const : []),
        ...(takes_origin_target(kind) ? ["target", "origin"] as const : [])
    ];
};

const field_value = (channel: GaugeChannel, field: PresetField): number | null => {
    switch (field) {
        case "minimum":
        case "maximum":
        case "decimals":
        case "dirty_epsilon":
            return channel.scale[field];
        default:
            return channel[field];
    }
};

const preset_value = (values: PresetValues, field: PresetField): number | null => values[field];

/**
 * The preset fields of a channel the user changed: the ones that differ from its preset in its
 * current unit. A channel whose unit has no preset values has nothing to compare, and no edits.
 */
export const edited_fields = (catalogue: GaugeCatalogue, widget: GaugeInstance, channel_index: number): PresetField[] => {
    const channel = widget.channels[channel_index];
    const quantity = channel_quantity(catalogue, widget, channel_index);
    if (channel === undefined || quantity === undefined || channel.unit === null) {
        return [];
    }
    const preset = channel_preset(catalogue, widget, channel_index, quantity);
    const values = preset?.by_unit[channel.unit];
    if (values === undefined) {
        return [];
    }
    return preset_fields_for(widget.kind, channel_index).filter((field) => field_value(channel, field) !== preset_value(values, field));
};

/** What the unit step chooses. */
export interface UnitChoice {
    quantity: Quantity;
    unit: DisplayUnitId;
    /** The preset to load; none leaves the scale as it is. */
    preset: Preset | undefined;
}

/** A channel shown in `choice.unit`: the unit's conversion, and its preset in the fields the kind
 * takes. A field the kind does not take is unset. */
export const channel_with_unit = (kind: GaugeKind, channel_index: number, channel: GaugeChannel, choice: UnitChoice): GaugeChannel => {
    const option = choice.quantity.options.find((candidate) => candidate.unit === choice.unit);
    if (option === undefined) {
        throw new Error(`'${choice.unit}' is not a unit of ${choice.quantity.id}`);
    }
    const values = choice.preset?.by_unit[choice.unit];
    const fields = new Set(preset_fields_for(kind, channel_index));
    const from_preset = (field: PresetField, current: number | null): number | null =>
        !fields.has(field) ? null : values === undefined ? current : preset_value(values, field);
    return {
        ...channel,
        source_unit: choice.quantity.dictionary_unit,
        unit: option.unit,
        gain: option.gain,
        offset: option.offset,
        scale: values === undefined
            ? { ...channel.scale }
            : { minimum: values.minimum, maximum: values.maximum, decimals: values.decimals, dirty_epsilon: values.dirty_epsilon },
        warn_lo: from_preset("warn_lo", channel.warn_lo),
        warn_hi: from_preset("warn_hi", channel.warn_hi),
        target: from_preset("target", channel.target),
        origin: from_preset("origin", channel.origin)
    };
};

// --- writing a type channel to every widget that shows it ----------------------------------------

/** One channel of one widget. */
export interface ChannelRef {
    widget_id: string;
    channel_index: number;
}

/**
 * The channels a change to `widget`'s channel is written to: on a predefined gauge, every widget of
 * the gauge showing the same type channel; on `columns`, for the shared fields, every channel;
 * otherwise the channel alone.
 */
export const linked_channels = (view: DisplayView, widget: GaugeInstance, channel_index: number, shared: boolean): ChannelRef[] => {
    if (shared && widget.kind === "columns") {
        return widget.channels.map((_, index) => ({ widget_id: widget.id, channel_index: index }));
    }
    const group = widget.type_group;
    const type_channel = group?.type_channels[channel_index];
    if (group === undefined || type_channel === undefined) {
        return [{ widget_id: widget.id, channel_index }];
    }
    return view.widgets.flatMap((candidate) => candidate.type_group?.id !== group.id
        ? []
        : candidate.type_group.type_channels.flatMap((shown, index) => shown === type_channel ? [{ widget_id: candidate.id, channel_index: index }] : []));
};

/** Applies `change` to every linked channel and returns the widgets that changed. */
const rewrite = (
    view: DisplayView,
    refs: readonly ChannelRef[],
    change: (widget: GaugeInstance, channel_index: number, channel: GaugeChannel) => GaugeChannel
): GaugeInstance[] => {
    const by_widget = new Map<string, number[]>();
    for (const ref of refs) {
        by_widget.set(ref.widget_id, [...by_widget.get(ref.widget_id) ?? [], ref.channel_index]);
    }
    return view.widgets.filter((widget) => by_widget.has(widget.id)).map((widget) => {
        const indices = by_widget.get(widget.id)!;
        const next = clone_widget(widget);
        return { ...next, channels: next.channels.map((channel, index) => indices.includes(index) ? change(widget, index, channel) : channel) };
    });
};

const required_widget = (view: DisplayView, widget_id: string): GaugeInstance => {
    const widget = view.widgets.find((candidate) => candidate.id === widget_id);
    if (widget === undefined) {
        throw new Error(`no widget '${widget_id}' in view '${view.id}'`);
    }
    return widget;
};

/** The unit step on one channel, written to every channel linked to it. */
export const apply_unit = (view: DisplayView, widget_id: string, channel_index: number, choice: UnitChoice): GaugeInstance[] => {
    const widget = required_widget(view, widget_id);
    return rewrite(view, linked_channels(view, widget, channel_index, true), (owner, index, channel) =>
        channel_with_unit(owner.kind, index, channel, choice));
};

/**
 * The measurement step: binds a signal of `quantity`. Rebinding to a signal of another quantity
 * resets the unit to that quantity's first and loads its preset (scale_rules); within one quantity
 * only the signal changes. A lamp's channel keeps its numeric fields unset.
 */
export const apply_signal = (
    catalogue: GaugeCatalogue,
    view: DisplayView,
    widget_id: string,
    channel_index: number,
    signal_name: string,
    quantity: Quantity
): GaugeInstance[] => {
    const widget = required_widget(view, widget_id);
    const current = channel_quantity(catalogue, widget, channel_index);
    const quantity_changes = current?.id !== quantity.id && widget.kind !== "lamp";
    const first_unit = quantity.options[0]?.unit;
    const bound = rewrite(view, linked_channels(view, widget, channel_index, false), (_owner, _index, channel) => ({
        ...channel,
        signal_name,
        source_unit: quantity.dictionary_unit
    }));
    if (!quantity_changes || first_unit === undefined) {
        return bound;
    }
    const rebound_view: DisplayView = { ...view, widgets: view.widgets.map((candidate) => bound.find((item) => item.id === candidate.id) ?? candidate) };
    return apply_unit(rebound_view, widget_id, channel_index, { quantity, unit: first_unit, preset: presets_for_quantity(catalogue, quantity.id)[0] });
};

/** A change to a channel's label, scale, thresholds, target or origin. */
export interface ChannelFieldUpdate {
    label?: string;
    scale?: Partial<GaugeChannel["scale"]>;
    warn_lo?: number | null;
    warn_hi?: number | null;
    target?: number | null;
    origin?: number | null;
}

/**
 * A field edit, written to every channel linked to it: on `columns` the scale goes to every
 * channel and the thresholds stay on channel 0; on a predefined gauge every widget showing the
 * type channel takes it, where its kind takes the field.
 */
export const apply_channel_fields = (view: DisplayView, widget_id: string, channel_index: number, update: ChannelFieldUpdate): GaugeInstance[] => {
    const widget = required_widget(view, widget_id);
    const shared = update.scale !== undefined && update.label === undefined &&
        update.warn_lo === undefined && update.warn_hi === undefined && update.target === undefined && update.origin === undefined;
    return rewrite(view, linked_channels(view, widget, channel_index, shared), (owner, index, channel) => ({
        ...channel,
        ...(update.label === undefined ? {} : { label: update.label }),
        scale: { ...channel.scale, ...update.scale },
        ...(update.warn_lo === undefined || !takes_thresholds(owner.kind, index) ? {} : { warn_lo: update.warn_lo }),
        ...(update.warn_hi === undefined || !takes_thresholds(owner.kind, index) ? {} : { warn_hi: update.warn_hi }),
        ...(update.target === undefined || !takes_origin_target(owner.kind) ? {} : { target: update.target }),
        ...(update.origin === undefined || !takes_origin_target(owner.kind) ? {} : { origin: update.origin })
    }));
};

// --- measurement choices -----------------------------------------------------------------------

export interface SignalChoices {
    /** Dictionary signals in the quantity's dictionary unit, of the kind's value type. */
    listed: SignalCatalogEntry[];
    /** Signals the catalogue proposes for that unit that the dictionary does not carry yet: listed
     * under "Not in this dictionary"; the gauge shows unavailable until it does. */
    proposed: string[];
}

/**
 * The measurement step's list. The dictionary knows units, not quantities, so `pressure_boost` and
 * `pressure_fluid` list the same `kPa` signals, and the proposed ones of both.
 */
export const signal_choices = (catalogue: GaugeCatalogue, quantity: Quantity, signals: readonly SignalCatalogEntry[]): SignalChoices => {
    const value_type = quantity.dictionary_unit === "bool" ? "bool" : "f32";
    const listed = signals.filter((signal) => signal.unit === quantity.dictionary_unit && signal.type === value_type);
    const names = new Set(signals.map((signal) => signal.name));
    const proposed: string[] = [];
    for (const type of catalogue.types) {
        for (const channel of type.channels) {
            if (channel.proposed && channel.source_unit === quantity.dictionary_unit && !names.has(channel.example_signal) &&
                !proposed.includes(channel.example_signal)) {
                proposed.push(channel.example_signal);
            }
        }
    }
    return { listed, proposed };
};

// --- making gauges -----------------------------------------------------------------------------

/** `<prefix>-<n>`, the first `n` from 1 that no view, widget, group or style uses. */
export const next_free_id = (document: DisplayDocument, prefix: string): string => {
    const used = new Set([
        ...document.styles.map((style) => style.id),
        ...document.views.map((view) => view.id),
        ...document.views.flatMap((view) => view.widgets.flatMap((widget) => [widget.id, ...widget.type_group === undefined ? [] : [widget.type_group.id]]))
    ]);
    for (let number = 1; ; number++) {
        const candidate = `${prefix}-${String(number)}`;
        if (!used.has(candidate) && ![...used].some((id) => id.startsWith(`${candidate}-`))) {
            return candidate;
        }
    }
};

export interface Panel {
    width_px: number;
    height_px: number;
}

const centred = (panel: Panel, width: number, height: number): PixelBounds => ({
    x: Math.round((panel.width_px - width) / 2),
    y: Math.round((panel.height_px - height) / 2),
    width,
    height
});

/** The recipe a type builds in a style: the style's own, when it has one, or the default. */
export const recipe_for = (type: GaugeType, gauge_style: string): readonly RecipeWidget[] => type.recipe_by_style[gauge_style] ?? type.recipe;

/** A recipe slot placed in a gauge's area, in whole pixels. */
export const slot_bounds = (area: PixelBounds, slot: RecipeWidget["slot"]): PixelBounds => {
    const [x, y, slot_width, slot_height] = slot;
    return {
        x: area.x + Math.round(x * area.width),
        y: area.y + Math.round(y * area.height),
        width: Math.max(1, Math.round(slot_width * area.width)),
        height: Math.max(1, Math.round(slot_height * area.height))
    };
};

/**
 * The size a type's gauge starts at: the toolbox's default, raised to the type's minimum in the
 * style when it is below it (`status_lamp` is 100 × 48 by default, and 60 px tall in fine_line).
 */
export const default_gauge_size = (context: DesignerContext, type: GaugeType, gauge_style: string, panel: Panel): [number, number] => {
    const [default_width, default_height] = context.catalogue.rules.toolbox.default_size_px[type.type_id] ?? [panel.width_px, panel.height_px];
    const recipe = recipe_for(type, gauge_style);
    const minimum = recipe.length === 1
        ? min_size_of(context, { ...placeholder_widget(recipe[0]!.kind), type_ref: type.type_id }, gauge_style)
        : null;
    return [
        Math.min(panel.width_px, Math.max(default_width, minimum?.[0] ?? 0)),
        Math.min(panel.height_px, Math.max(default_height, minimum?.[1] ?? 0))
    ];
};

/**
 * A predefined gauge: the type's widgets with the type's flags, variant, param and slots, each
 * channel from its preset in the quantity's first unit and bound to the type's example signal.
 * The slots are placed in `area`; without one, in the default size (`default_gauge_size()`),
 * centred.
 */
export const create_gauge = (
    context: DesignerContext,
    document: DisplayDocument,
    type: GaugeType,
    style: GaugeStyle,
    panel: Panel,
    area?: PixelBounds
): GaugeInstance[] => {
    const recipe = recipe_for(type, style.gauge_style);
    const group_id = next_free_id(document, type.type_id);
    const [width, height] = default_gauge_size(context, type, style.gauge_style, panel);
    const placed = area ?? centred(panel, width, height);
    return recipe.map((item, index) => {
        return {
            id: `${group_id}-${String(index + 1)}`,
            kind: item.kind,
            style_id: style.id,
            bounds: slot_bounds(placed, item.slot),
            variant: item.variant,
            flags: flags_of(item.flags),
            param: item.param,
            channels: item.channels.map((channel_index, position) => {
                const type_channel = type.channels[channel_index]!;
                return channel_for(context.catalogue, item.kind, position, type_channel, { label: label_of_role(type_channel.role) });
            }),
            reference_run: [],
            type_ref: type.type_id,
            type_group: { id: group_id, type_channels: [...item.channels] }
        };
    });
};

const flags_of = (names: readonly string[]): WidgetFlags => ({
    show_value: names.includes("show_value"),
    show_label: names.includes("show_label"),
    show_peak: names.includes("show_peak"),
    show_level_bar: names.includes("show_level_bar")
});

const label_of_role = (role: string): string => role.toUpperCase().replace(/[^\x20-\x7e]/gu, "").slice(0, 15);

const placeholder_widget = (kind: GaugeKind): GaugeInstance => ({
    id: "", kind, style_id: "", bounds: { x: 0, y: 0, width: 1, height: 1 }, variant: 0,
    flags: { show_value: false, show_label: false, show_peak: false, show_level_bar: false }, param: 0, channels: [], reference_run: []
});

/** The size a custom widget starts at: the editor's choice, not the catalogue's, and at least each
 * kind's minimum in every style (`design_check.test.ts` holds it so). */
export const CUSTOM_KIND_SIZE_PX: Readonly<Record<GaugeKind, readonly [number, number]>> = {
    dial: [240, 240],
    number: [180, 120],
    bar: [240, 80],
    lamp: [100, 60],
    dual: [260, 260],
    columns: [260, 260],
    gforce: [240, 240],
    strip: [260, 210],
    xy: [260, 260]
};

/**
 * One ordinary widget of `kind`, from the custom toolbox: the first type in the toolbox's order
 * that builds a widget of the kind gives its flags, variant, param and channels, and the widget
 * names no type (`type_ref` is for a gauge made from one).
 */
export const create_custom_widget = (
    context: DesignerContext,
    document: DisplayDocument,
    kind: GaugeKind,
    style: GaugeStyle,
    panel: Panel,
    bounds?: PixelBounds
): GaugeInstance => {
    const { catalogue } = context;
    const template = catalogue.rules.toolbox.order
        .map((type_id) => catalogue.types.find((type) => type.type_id === type_id))
        .flatMap((type) => type === undefined ? [] : type.recipe.filter((item) => item.kind === kind).map((item) => ({ type, item })))[0];
    if (template === undefined) {
        throw new Error(`no gauge type builds a ${kind} widget`);
    }
    const [width, height] = CUSTOM_KIND_SIZE_PX[kind];
    return {
        id: next_free_id(document, kind),
        kind,
        style_id: style.id,
        bounds: bounds === undefined ? centred(panel, width, height) : { ...bounds },
        variant: template.item.variant,
        flags: kind === "lamp" ? flags_of(["show_label"]) : { ...flags_of(template.item.flags), show_value: true, show_label: true },
        param: template.item.param,
        channels: template.item.channels.map((channel_index, position) => {
            const type_channel = template.type.channels[channel_index]!;
            return channel_for(catalogue, kind, position, type_channel, { label: label_of_role(type_channel.role) });
        }),
        reference_run: []
    };
};

/** "Customise": the gauge's widgets become ordinary widgets. `type_ref` stays, so the origin
 * stays traceable; undo is the only way back. */
export const customise = (widgets: readonly GaugeInstance[]): GaugeInstance[] =>
    widgets.map((widget) => {
        const next = clone_widget(widget);
        delete next.type_group;
        return next;
    });

/** Whether a widget is part of a predefined gauge: its geometry, flags and slots are the type's. */
export const is_predefined = (widget: GaugeInstance): boolean => widget.type_group !== undefined;

/** Every widget of the predefined gauge `widget` belongs to, or the widget alone. */
export const gauge_members = (view: DisplayView, widget: GaugeInstance): GaugeInstance[] =>
    widget.type_group === undefined
        ? [widget]
        : view.widgets.filter((candidate) => candidate.type_group?.id === widget.type_group?.id);

// --- style records -----------------------------------------------------------------------------

/** A style record of `gauge_style` in a palette, which may be another style's. */
export const style_record_for = (book: GaugeStyleBook, gauge_style: GaugeStyleId, palette_id: string, id: string): GaugeStyle => {
    const sheet = style_sheet_of(book, gauge_style);
    const palette = palette_sheet_of(book, palette_id);
    if (palette === undefined) {
        throw new Error(`no palette '${palette_id}'`);
    }
    return {
        id,
        name: `${sheet.name} · ${palette.name}`,
        gauge_style,
        palette_id,
        font_id: palette.font_id,
        colors: { ...palette.colors },
        light_face: palette.light_face
    };
};

/** A record of the document that compiles to the same style as `record`, to point a gauge at
 * instead of adding one. */
export const matching_record = (document: DisplayDocument, record: GaugeStyle): GaugeStyle | undefined => {
    const key = compiled_style_key(record);
    return document.styles.find((style) => compiled_style_key(style) === key && style.palette_id === record.palette_id);
};

/** The style first offered: the style's dark default palette (color_rules.first_palette_offered). */
export const default_palette_of = (book: GaugeStyleBook, gauge_style: string): string => {
    const sheet = style_sheet_of(book, gauge_style);
    return (sheet.palettes.find((palette) => !palette.light_face) ?? sheet.palettes[0])?.palette_id ?? "";
};

/** A quantity by ID, for callers holding only the catalogue. */
export const quantity_by_id = (catalogue: GaugeCatalogue, id: string): Quantity => quantity_of(catalogue, id);
