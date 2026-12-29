// Where a gauge from the library goes (EDITOR_NOTES, "Adding and replacing a gauge").
//
// One gauge type per screen by default: a click on a type or custom kind replaces every gauge of
// the view, and `replace_view()` builds the new gauge at its default size, centred, carrying over
// the replaced gauges' measurements.
//
// With one gauge selected on a view of several, the click replaces that gauge: `replace_gauge()`
// builds the new gauge in the replaced gauge's area, scaled to the new type's slots, and carries
// over the measurement, unit and label of each channel whose quantity the new channel accepts. A
// lamp keeps its default size inside that area; a gauge smaller than its minimum is raised to it.
// When the result would leave the safe circle it is shrunk about its centre, down to its minimum,
// then slid toward the panel's centre.
//
// "+ Add to screen" (or Shift+click) adds it alongside: `add_gauge()` puts it on an empty view at
// its default size; otherwise in the largest free area, the type's default shape scaled, that
// keeps its content shapes inside the safe circle and at least `min_gap_px` from every other
// gauge's and from the degraded badge's zone. When none fits, it goes at its default size,
// centred, and the overlap warning says so.
//
// Every function is pure: it returns the widgets, and the editor session commits them.

import { channel_for, quantity_of, type GaugeCatalogue, type GaugeType, type Quantity, type RecipeWidget, type TypeChannel } from "../catalogue/gauge_catalogue";
import type { GaugeKind } from "../domain/gauge_enums";
import { clone_widget, type DisplayDocument, type DisplayView, type GaugeChannel, type GaugeInstance, type GaugeStyle, type PixelBounds } from "../domain/model";
import { min_size_factor, min_size_of, type DesignerContext } from "./design_check";
import {
    channel_preset,
    channel_quantity,
    channel_with_unit,
    create_custom_widget,
    create_gauge,
    CUSTOM_KIND_SIZE_PX,
    default_gauge_size,
    gauge_type_for,
    recipe_for,
    slot_bounds,
    type Panel
} from "./flow";
import { content_shapes_of, shape_gap, shape_inside_circle, type PanelShape } from "./layout_geometry";

/** What the library's entry builds: a predefined type, or one custom widget of a kind. */
export type LibraryChoice =
    | { kind: "type"; type: GaugeType }
    | { kind: "custom"; widget_kind: GaugeKind };

/** What a library entry does when clicked. */
export type LibraryAction =
    /** "+ Add to screen" or Shift+click, or a click on an empty view: `add_gauge()`. */
    | { action: "add" }
    /** A plain click: every gauge of the view is replaced, `replace_view()`. */
    | { action: "replace_view"; gauges: number }
    /** A plain click with one gauge selected on a view of several: `replace_gauge()`. */
    | { action: "replace_gauge"; members: GaugeInstance[] }
    /** Several gauges selected, but not all of them: the user is asked to select one. */
    | { action: "select_one" };

/** A view's gauges: a predefined gauge's widgets are one, any other widget is its own. */
export const view_gauges = (view: DisplayView): GaugeInstance[][] => {
    const gauges = new Map<string, GaugeInstance[]>();
    for (const widget of view.widgets) {
        const key = widget.type_group?.id ?? `widget:${widget.id}`;
        gauges.set(key, [...gauges.get(key) ?? [], widget]);
    }
    return [...gauges.values()];
};

/**
 * What a library click does (EDITOR_NOTES, "Adding and replacing a gauge"): one gauge type per
 * screen by default, so a plain click replaces the view's gauges, or with one gauge selected on a
 * view of several, that gauge; adding alongside is the explicit action.
 */
export const library_action = (view: DisplayView, selected_ids: readonly string[], add: boolean): LibraryAction => {
    const gauges = view_gauges(view);
    if (add || gauges.length === 0) {
        return { action: "add" };
    }
    const selected = new Set(selected_ids);
    const chosen = gauges.filter((members) => members.some((widget) => selected.has(widget.id)));
    if (chosen.length === 1 && gauges.length > 1) {
        return { action: "replace_gauge", members: chosen[0]! };
    }
    if (chosen.length > 1 && chosen.length < gauges.length) {
        return { action: "select_one" };
    }
    return { action: "replace_view", gauges: gauges.length };
};

/** How `add_gauge()` placed the gauge. */
export type AddPlacement =
    /** The view was empty: the default size, centred. */
    | "empty_view"
    /** The largest free area. */
    | "free_area"
    /** No free area fits it: the default size, centred, overlapping. */
    | "no_free_area";

/** A gauge built once, to be placed in any area. */
interface Blueprint {
    widgets: readonly GaugeInstance[];
    slots: readonly RecipeWidget["slot"][];
    default_size: readonly [number, number];
    min_size: readonly [number, number];
    /** A lamp is an indicator, not a face: it keeps its default size. */
    keeps_default_size: boolean;
}

const WHOLE: RecipeWidget["slot"] = [0, 0, 1, 1];

/**
 * The smallest area whose widgets each reach their own minimum: the type's minimum, grown a pixel
 * at a time where a slot's rounding falls short of its widget's (a bar in a 0.66 slot of 240 px
 * is 158 px; its minimum is 158.4).
 */
const smallest_area = (context: DesignerContext, widgets: readonly GaugeInstance[], slots: readonly RecipeWidget["slot"][], start: readonly [number, number], gauge_style: string, panel: Panel): [number, number] => {
    let [width, height] = start;
    const minimums = widgets.map((widget) => min_size_of(context, widget, gauge_style));
    for (let tries = 0; tries < 16; tries++) {
        const area = { x: 0, y: 0, width, height };
        const short = slots.map((slot, index) => ({ bounds: slot_bounds(area, slot), minimum: minimums[index] }));
        const wide = short.some(({ bounds, minimum }) => minimum !== null && minimum !== undefined && bounds.width < minimum[0]);
        const tall = short.some(({ bounds, minimum }) => minimum !== null && minimum !== undefined && bounds.height < minimum[1]);
        if (!wide && !tall) {
            break;
        }
        width = Math.min(panel.width_px, width + (wide ? 1 : 0));
        height = Math.min(panel.height_px, height + (tall ? 1 : 0));
    }
    return [width, height];
};

const blueprint_of = (context: DesignerContext, document: DisplayDocument, choice: LibraryChoice, style: GaugeStyle, panel: Panel): Blueprint => {
    if (choice.kind === "type") {
        const recipe = recipe_for(choice.type, style.gauge_style);
        const factor = min_size_factor(context.catalogue.rules, style.gauge_style);
        const widgets = create_gauge(context, document, choice.type, style, panel);
        const slots = recipe.map((item) => item.slot);
        const type_minimum = [Math.ceil(choice.type.min_size_px[0] * factor - 1e-9), Math.ceil(choice.type.min_size_px[1] * factor - 1e-9)] as const;
        return {
            widgets,
            slots,
            default_size: default_gauge_size(context, choice.type, style.gauge_style, panel),
            min_size: smallest_area(context, widgets, slots, type_minimum, style.gauge_style, panel),
            keeps_default_size: recipe.length === 1 && recipe[0]!.kind === "lamp"
        };
    }
    const widget = create_custom_widget(context, document, choice.widget_kind, style, panel);
    return {
        widgets: [widget],
        slots: [WHOLE],
        default_size: CUSTOM_KIND_SIZE_PX[choice.widget_kind],
        min_size: min_size_of(context, widget, style.gauge_style) ?? [1, 1],
        keeps_default_size: choice.widget_kind === "lamp"
    };
};

const place = (blueprint: Blueprint, area: PixelBounds): GaugeInstance[] =>
    blueprint.widgets.map((widget, index) => ({ ...clone_widget(widget), bounds: slot_bounds(area, blueprint.slots[index]!) }));

const build = (context: DesignerContext, document: DisplayDocument, choice: LibraryChoice, style: GaugeStyle, panel: Panel, area?: PixelBounds): GaugeInstance[] =>
    choice.kind === "type"
        ? create_gauge(context, document, choice.type, style, panel, area)
        : [create_custom_widget(context, document, choice.widget_kind, style, panel, area)];

/** A widget's content shapes on the panel, in its style; none when the style has no sheet for it. */
export const widget_shapes = (context: DesignerContext, style: GaugeStyle | undefined, widget: GaugeInstance): PanelShape[] => {
    const sheet = style === undefined ? undefined : context.styles.styles.find((candidate) => candidate.style_id === style.gauge_style)?.kinds[widget.kind];
    return sheet === undefined ? [] : content_shapes_of(sheet, widget);
};

/** The degraded badge's reserved zone, as a shape, when the rules give it as a circle. */
const badge_zone = (context: DesignerContext): PanelShape[] => {
    const zone = context.catalogue.rules.layout.reserved_zones.find((candidate) => candidate["for"] === "degraded_badge" && candidate["shape"] === "circle");
    const { cx, cy, r } = (zone ?? {}) as { cx?: unknown; cy?: unknown; r?: unknown };
    return typeof cx === "number" && typeof cy === "number" && typeof r === "number" ? [{ shape: "circle", cx, cy, r }] : [];
};

const inside_safe_circle =(context: DesignerContext, style: GaugeStyle, widgets: readonly GaugeInstance[]): boolean => {
    const safe = context.catalogue.rules.layout.safe_circle;
    return widgets.every((widget) => widget_shapes(context, style, widget).every((shape) => shape_inside_circle(shape, safe)));
};

const clear_of = (context: DesignerContext, style: GaugeStyle, widgets: readonly GaugeInstance[], others: readonly PanelShape[]): boolean => {
    const gap = context.catalogue.rules.layout.min_gap_px;
    return widgets.every((widget) => widget_shapes(context, style, widget).every((shape) => others.every((other) => shape_gap(shape, other) >= gap)));
};

/** A rectangle of `width` × `height` centred on a point, moved inside the panel. */
const rectangle_at = (panel: Panel, cx: number, cy: number, width: number, height: number): PixelBounds => {
    const w = Math.max(1, Math.min(panel.width_px, Math.round(width)));
    const h = Math.max(1, Math.min(panel.height_px, Math.round(height)));
    return {
        x: Math.max(0, Math.min(panel.width_px - w, Math.round(cx - w / 2))),
        y: Math.max(0, Math.min(panel.height_px - h, Math.round(cy - h / 2))),
        width: w,
        height: h
    };
};

const union_of = (widgets: readonly GaugeInstance[]): PixelBounds => {
    const left = Math.min(...widgets.map((widget) => widget.bounds.x));
    const top = Math.min(...widgets.map((widget) => widget.bounds.y));
    const right = Math.max(...widgets.map((widget) => widget.bounds.x + widget.bounds.width));
    const bottom = Math.max(...widgets.map((widget) => widget.bounds.y + widget.bounds.height));
    return { x: left, y: top, width: right - left, height: bottom - top };
};

/**
 * The area a gauge occupies: for a predefined gauge, the area its type's slots were placed in,
 * worked back from a widget's bounds and its slot (a quad split's area is the whole face, not the
 * four numbers' union); for anything else, the union of its widgets' bounds.
 */
export const gauge_area = (catalogue: GaugeCatalogue, members: readonly GaugeInstance[], panel: Panel): PixelBounds => {
    const first = members[0];
    if (first === undefined) {
        throw new Error("a gauge has at least one widget");
    }
    const type = gauge_type_for(catalogue, first);
    if (type !== undefined && first.type_group !== undefined) {
        for (const recipe of [type.recipe, ...Object.values(type.recipe_by_style)]) {
            const matched = members.flatMap((member) => {
                const channels = JSON.stringify(member.type_group?.type_channels ?? []);
                const item = recipe.find((candidate) => candidate.kind === member.kind && JSON.stringify(candidate.channels) === channels);
                return item === undefined ? [] : [{ member, slot: item.slot }];
            });
            if (matched.length === 0) {
                continue;
            }
            // The members' union against their slots' union: the widest span rounds least.
            const bounds = union_of(matched.map((entry) => entry.member));
            const slot_left = Math.min(...matched.map((entry) => entry.slot[0]));
            const slot_top = Math.min(...matched.map((entry) => entry.slot[1]));
            const slot_width = Math.max(...matched.map((entry) => entry.slot[0] + entry.slot[2])) - slot_left;
            const slot_height = Math.max(...matched.map((entry) => entry.slot[1] + entry.slot[3])) - slot_top;
            if (slot_width > 0 && slot_height > 0) {
                const width = bounds.width / slot_width;
                const height = bounds.height / slot_height;
                const x = bounds.x - slot_left * width;
                const y = bounds.y - slot_top * height;
                const estimate = rectangle_at(panel, x + width / 2, y + height / 2, width, height);
                // The slots were placed with rounding: the area near the estimate that places
                // every member exactly where it is, axis by axis, when there is one.
                // The toolbox's default size is tried first: a gauge seldom leaves it.
                const [default_width, default_height] = catalogue.rules.toolbox.default_size_px[type.type_id] ?? [panel.width_px, panel.height_px];
                const exact = (start: number, size: number, limit: number, axis: "x" | "y"): [number, number] => {
                    const preferred = (axis === "x" ? default_width : default_height) - size;
                    const steps = Math.abs(preferred) <= 3 ? [preferred, 0, 1, -1, 2, -2, 3, -3] : [0, 1, -1, 2, -2, 3, -3];
                    for (const size_step of steps) {
                        for (const start_step of [0, 1, -1, 2, -2, 3, -3]) {
                            const s = start + start_step;
                            const n = size + size_step;
                            if (s < 0 || n < 1 || s + n > limit) {
                                continue;
                            }
                            const area = axis === "x" ? { x: s, y: 0, width: n, height: 1 } : { x: 0, y: s, width: 1, height: n };
                            if (matched.every(({ member, slot }) => {
                                const placed = slot_bounds(area, slot);
                                return axis === "x"
                                    ? placed.x === member.bounds.x && placed.width === member.bounds.width
                                    : placed.y === member.bounds.y && placed.height === member.bounds.height;
                            })) {
                                return [s, n];
                            }
                        }
                    }
                    return axis === "x" ? [estimate.x, estimate.width] : [estimate.y, estimate.height];
                };
                const [exact_x, exact_width] = exact(estimate.x, estimate.width, panel.width_px, "x");
                const [exact_y, exact_height] = exact(estimate.y, estimate.height, panel.height_px, "y");
                return { x: exact_x, y: exact_y, width: exact_width, height: exact_height };
            }
        }
    }
    return union_of(members);
};

/** The new gauge's shape in `target`: its default shape scaled to fit, or a lamp's default size;
 * at least its minimum; centred where the target was. */
const replacement_area = (blueprint: Blueprint, target: PixelBounds, panel: Panel): PixelBounds => {
    const [default_width, default_height] = blueprint.default_size;
    const fit = blueprint.keeps_default_size ? 1 : Math.min(target.width / default_width, target.height / default_height);
    let width = default_width * fit;
    let height = default_height * fit;
    const raise = Math.max(1, blueprint.min_size[0] / width, blueprint.min_size[1] / height);
    width *= raise;
    height *= raise;
    return rectangle_at(panel, target.x + target.width / 2, target.y + target.height / 2, width, height);
};

/**
 * The first area, from `area` shrunk about its centre down to the minimum and then slid toward the
 * panel's centre, whose gauge `accept` takes; null when none does.
 */
const settle = (blueprint: Blueprint, area: PixelBounds, panel: Panel, accept: (widgets: GaugeInstance[]) => boolean): PixelBounds | null => {
    const cx = area.x + area.width / 2;
    const cy = area.y + area.height / 2;
    const min_scale = Math.min(1, Math.max(blueprint.min_size[0] / area.width, blueprint.min_size[1] / area.height));
    const scales: number[] = [];
    for (let scale = 1; scale > min_scale; scale -= 0.02) {
        scales.push(scale);
    }
    scales.push(min_scale);
    for (let slide = 0; slide <= 10; slide++) {
        const t = slide / 10;
        const x = cx + (panel.width_px / 2 - cx) * t;
        const y = cy + (panel.height_px / 2 - cy) * t;
        for (const scale of scales) {
            const candidate = rectangle_at(panel, x, y, Math.max(blueprint.min_size[0], area.width * scale), Math.max(blueprint.min_size[1], area.height * scale));
            if (accept(place(blueprint, candidate))) {
                return candidate;
            }
        }
    }
    return null;
};

/**
 * The largest area, of the gauge's default shape, whose gauge stays inside the safe circle and
 * clear of `others`; at the largest size that fits anywhere, the position nearest the panel's
 * centre. Null when none fits, down to the minimum size.
 */
const free_area = (context: DesignerContext, blueprint: Blueprint, style: GaugeStyle, others: readonly PanelShape[], panel: Panel): PixelBounds | null => {
    const [default_width, default_height] = blueprint.default_size;
    const largest = blueprint.keeps_default_size ? 1 : Math.min(panel.width_px / default_width, panel.height_px / default_height);
    const smallest = Math.max(blueprint.min_size[0] / default_width, blueprint.min_size[1] / default_height);
    const scales: number[] = [];
    for (let scale = largest; scale > smallest; scale -= 0.04) {
        scales.push(scale);
    }
    scales.push(smallest);
    const accept = (widgets: GaugeInstance[]): boolean => inside_safe_circle(context, style, widgets) && clear_of(context, style, widgets, others);
    for (const scale of scales) {
        const width = Math.min(panel.width_px, Math.round(Math.max(blueprint.min_size[0], default_width * scale)));
        const height = Math.min(panel.height_px, Math.round(Math.max(blueprint.min_size[1], default_height * scale)));
        const step = Math.max(2, Math.round(Math.min(width, height) / 16));
        let best: { area: PixelBounds; distance: number } | null = null;
        for (let y = 0; y + height <= panel.height_px; y += step) {
            for (let x = 0; x + width <= panel.width_px; x += step) {
                const area = { x, y, width, height };
                const distance = Math.hypot(x + width / 2 - panel.width_px / 2, y + height / 2 - panel.height_px / 2);
                if ((best === null || distance < best.distance) && accept(place(blueprint, area))) {
                    best = { area, distance };
                }
            }
        }
        if (best !== null) {
            return best.area;
        }
    }
    return null;
};

// --- carrying channels over ----------------------------------------------------------------------

/** A channel of the replaced gauge: for a predefined gauge, one per type channel. */
interface ChannelSource {
    widget: GaugeInstance;
    index: number;
    channel: GaugeChannel;
    quantity: Quantity;
}

/** A channel of the new gauge: a type channel, written to every widget channel that shows it, or
 * one custom widget's channel. */
interface ChannelTarget {
    refs: { widget: number; channel: number }[];
    quantity: Quantity;
    type_channel: TypeChannel | null;
    kind: GaugeKind;
}

/**
 * The replaced channels, gauge by gauge in the order the gauges first appear: a predefined
 * gauge's once per type channel, in type-channel order; a custom widget's in its own order.
 */
const sources_of = (catalogue: GaugeCatalogue, replaced: readonly GaugeInstance[]): ChannelSource[] => {
    const sources: { gauge: number; order: number; source: ChannelSource }[] = [];
    const gauges: string[] = [];
    const seen = new Set<string>();
    replaced.forEach((widget) => {
        const gauge_key = widget.type_group?.id ?? `widget:${widget.id}`;
        if (!gauges.includes(gauge_key)) {
            gauges.push(gauge_key);
        }
        const gauge = gauges.indexOf(gauge_key);
        widget.channels.forEach((channel, index) => {
            const type_channel = widget.type_group?.type_channels[index];
            if (type_channel !== undefined) {
                const key = `${gauge_key}:${String(type_channel)}`;
                if (seen.has(key)) {
                    return;
                }
                seen.add(key);
            }
            const quantity = channel_quantity(catalogue, widget, index);
            if (quantity !== undefined && channel.signal_name !== "") {
                sources.push({ gauge, order: type_channel ?? index, source: { widget, index, channel, quantity } });
            }
        });
    });
    return sources.sort((left, right) => left.gauge - right.gauge || left.order - right.order).map((entry) => entry.source);
};

const targets_of = (catalogue: GaugeCatalogue, widgets: readonly GaugeInstance[]): ChannelTarget[] => {
    const first = widgets[0];
    const type = first === undefined ? undefined : gauge_type_for(catalogue, first);
    if (type !== undefined && first?.type_group !== undefined) {
        return type.channels.map((type_channel, number) => ({
            refs: widgets.flatMap((widget, widget_index) => (widget.type_group?.type_channels ?? [])
                .flatMap((shown, channel) => shown === number ? [{ widget: widget_index, channel }] : [])),
            quantity: quantity_of(catalogue, type_channel.quantity),
            type_channel,
            kind: widgets[0]!.kind
        })).filter((target) => target.refs.length > 0);
    }
    return widgets.flatMap((widget, widget_index) => widget.channels.flatMap((_, channel) => {
        const quantity = channel_quantity(catalogue, widget, channel);
        return quantity === undefined ? [] : [{ refs: [{ widget: widget_index, channel }], quantity, type_channel: null, kind: widget.kind }];
    }));
};

const is_bool = (quantity: Quantity): boolean => quantity.dictionary_unit === "bool";

/**
 * Whether a new channel takes a replaced channel: first by the same quantity; then a type channel
 * takes any quantity of its dictionary unit (both pressures), and a custom channel any of its
 * value type (EDITOR_NOTES, "Two modes"), except a `columns` channel, which shares one quantity.
 */
const accepts = (target: ChannelTarget, source: ChannelSource, exact: boolean): boolean => {
    if (source.quantity.id === target.quantity.id) {
        return true;
    }
    if (exact) {
        return false;
    }
    if (target.type_channel !== null) {
        return source.quantity.dictionary_unit === target.quantity.dictionary_unit;
    }
    return target.kind !== "columns" && is_bool(source.quantity) === is_bool(target.quantity);
};

/** The new channel showing the source's measurement and label, in its unit when the channel's
 * quantity has it, with the channel's preset in that unit. */
const carried_channel = (catalogue: GaugeCatalogue, kind: GaugeKind, position: number, target: ChannelTarget, source: ChannelSource): GaugeChannel => {
    const quantity = target.type_channel === null ? source.quantity : target.quantity;
    const preset = target.type_channel === null
        ? channel_preset(catalogue, source.widget, source.index, source.quantity)?.id ?? null
        : target.type_channel.preset;
    const unit = source.channel.unit !== null && quantity.options.some((option) => option.unit === source.channel.unit) ? source.channel.unit : undefined;
    const type_channel: TypeChannel = {
        role: target.type_channel?.role ?? "",
        value_type: is_bool(quantity) ? "bool" : "f32",
        quantity: quantity.id,
        source_unit: quantity.dictionary_unit,
        example_signal: source.channel.signal_name,
        proposed: false,
        preset
    };
    return channel_for(catalogue, kind, position, type_channel, {
        label: source.channel.label,
        signal_name: source.channel.signal_name,
        ...(unit === undefined ? {} : { unit })
    });
};

/**
 * The new gauge's widgets with the replaced gauge's measurements, units and labels: each new
 * channel, in order, takes the first replaced channel of the same quantity, then the first it
 * accepts otherwise; a replaced channel is carried once. A channel nothing fits keeps the type's
 * own. On `columns` every channel then takes channel 0's unit.
 */
export const carry_channels = (catalogue: GaugeCatalogue, replaced: readonly GaugeInstance[], widgets: readonly GaugeInstance[]): GaugeInstance[] => {
    const sources = sources_of(catalogue, replaced);
    const targets = targets_of(catalogue, widgets);
    const used = new Set<ChannelSource>();
    const chosen = new Map<ChannelTarget, ChannelSource>();
    for (const exact of [true, false]) {
        for (const target of targets) {
            if (chosen.has(target)) {
                continue;
            }
            const source = sources.find((candidate) => !used.has(candidate) && accepts(target, candidate, exact));
            if (source !== undefined) {
                used.add(source);
                chosen.set(target, source);
            }
        }
    }
    const next = widgets.map((widget, widget_index) => ({
        ...clone_widget(widget),
        channels: widget.channels.map((channel, index) => {
            for (const [target, source] of chosen) {
                if (target.refs.some((ref) => ref.widget === widget_index && ref.channel === index)) {
                    return carried_channel(catalogue, widget.kind, index, target, source);
                }
            }
            return { ...channel, scale: { ...channel.scale } };
        })
    }));
    return next.map((widget) => {
        const [first] = widget.channels;
        if (widget.kind !== "columns" || first === undefined || first.unit === null) {
            return widget;
        }
        const quantity = channel_quantity(catalogue, widget, 0);
        if (quantity === undefined) {
            return widget;
        }
        return {
            ...widget,
            channels: widget.channels.map((channel, index) => index === 0 || (channel.unit === first.unit && channel.gain === first.gain && channel.offset === first.offset)
                ? channel
                : channel_with_unit(widget.kind, index, channel, { quantity, unit: first.unit!, preset: channel_preset(catalogue, widget, index, quantity) }))
        };
    });
};

// --- the two placements --------------------------------------------------------------------------

/**
 * The gauge that replaces `replaced` (a predefined gauge's widgets, or one widget): in its area,
 * in `style`, with its channels carried over. The caller removes `replaced` and adds these in one
 * step.
 */
export const replace_gauge = (
    context: DesignerContext,
    document: DisplayDocument,
    replaced: readonly GaugeInstance[],
    choice: LibraryChoice,
    style: GaugeStyle,
    panel: Panel
): GaugeInstance[] => {
    const blueprint = blueprint_of(context, document, choice, style, panel);
    const wanted = replacement_area(blueprint, gauge_area(context.catalogue, replaced, panel), panel);
    const area = settle(blueprint, wanted, panel, (widgets) => inside_safe_circle(context, style, widgets)) ?? wanted;
    return carry_channels(context.catalogue, replaced, build(context, document, choice, style, panel, area));
};

/**
 * The gauge that replaces every gauge of `view`: one gauge type per screen. It goes where it goes
 * on an empty view, at its default size, centred, and carries over the replaced gauges'
 * measurements, gauge by gauge in layer order. The caller removes the view's widgets and adds
 * these in one step.
 */
export const replace_view = (
    context: DesignerContext,
    document: DisplayDocument,
    view: DisplayView,
    choice: LibraryChoice,
    style: GaugeStyle,
    panel: Panel
): GaugeInstance[] => carry_channels(context.catalogue, view.widgets, build(context, document, choice, style, panel));

/** The gauge added to `view` alongside its gauges, and how it was placed. */
export const add_gauge = (
    context: DesignerContext,
    document: DisplayDocument,
    view: DisplayView,
    choice: LibraryChoice,
    style: GaugeStyle,
    panel: Panel
): { widgets: GaugeInstance[]; placement: AddPlacement } => {
    if (view.widgets.length === 0) {
        return { widgets: build(context, document, choice, style, panel), placement: "empty_view" };
    }
    const others = [
        ...view.widgets.flatMap((widget) => widget_shapes(context, document.styles.find((candidate) => candidate.id === widget.style_id), widget)),
        // Free space is also clear of the degraded badge's zone, which warns otherwise.
        ...badge_zone(context)
    ];
    const area = free_area(context, blueprint_of(context, document, choice, style, panel), style, others, panel);
    return area === null
        ? { widgets: build(context, document, choice, style, panel), placement: "no_free_area" }
        : { widgets: build(context, document, choice, style, panel, area), placement: "free_area" };
};
