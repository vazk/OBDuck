import { WIRE_GAUGE_STYLE, WIRE_VALUE_FONT, WIRE_WIDGET_FLAG, WIDGET_FLAG_NAMES } from "../domain/gauge_enums";
import type {
    DisplayDocument,
    GaugeChannel,
    GaugeInstance,
    GaugeStyle,
    SignalCatalogEntry,
    WidgetFlags
} from "../domain/model";
import { DISPLAY_PROFILES, type DisplayProfile } from "../domain/profiles";
import {
    compiled_style_key,
    validate_display_document,
    type DisplayValidationIssue,
    type DisplayValidationOptions
} from "../domain/validation";
import {
    DISPLAY_BUNDLE_IR_FORMAT,
    type CompiledChannel,
    type CompiledDisplayView,
    type CompiledGaugeStyle,
    type CompiledGaugeWidget,
    type CompiledSignalDependency,
    type DisplayBundleIr
} from "./ir";

export interface DisplayCompileOptions {
    // The selected dictionary is structurally compatible with the generated dictionary. It is
    // required here so compilation always validates against a concrete dictionary selection.
    signals: readonly SignalCatalogEntry[];
    profiles?: Readonly<Record<string, DisplayProfile>>;
    /** The project's brightness, 20 to 100 % (D-101). Absent or 0 is unset, and the Gauge keeps
     * its built-in level: an install with no project open. Not the document's: one level holds
     * for every Gauge in a car. The bundle rules refuse any other value. */
    brightness_percent?: number;
}

export type DisplayCompileResult =
    | {
          ok: true;
          ir: DisplayBundleIr;
          issues: readonly DisplayValidationIssue[];
      }
    | {
          ok: false;
          issues: readonly DisplayValidationIssue[];
      };

const compare_text = (left: string, right: string): number => (left < right ? -1 : left > right ? 1 : 0);

/** A compiled style's sort key: its wire numbers, so the order is the same whatever the IDs. */
const style_sort_key = (style: CompiledGaugeStyle): number[] => [
    WIRE_GAUGE_STYLE[style.gauge_style],
    WIRE_VALUE_FONT[style.font_id],
    style.light_face ? 1 : 0,
    style.colors.background_rgb,
    style.colors.foreground_rgb,
    style.colors.accent_rgb,
    style.colors.muted_rgb,
    style.colors.warning_rgb,
    style.colors.track_rgb,
    style.colors.accent2_rgb
];

const compare_styles = (left: CompiledGaugeStyle, right: CompiledGaugeStyle): number => {
    const left_key = style_sort_key(left);
    const right_key = style_sort_key(right);
    for (let index = 0; index < left_key.length; index++) {
        const difference = (left_key[index] ?? 0) - (right_key[index] ?? 0);
        if (difference !== 0) {
            return difference;
        }
    }
    return 0;
};

const compile_style = (style: GaugeStyle): CompiledGaugeStyle => ({
    gauge_style: style.gauge_style,
    font_id: style.font_id,
    colors: { ...style.colors },
    light_face: style.light_face
});

/** docs/14's producer rule: `flags` is computed from the user's choices, with no default. */
export const flags_of = (flags: WidgetFlags): number =>
    WIDGET_FLAG_NAMES.reduce((bits, name) => flags[name] ? bits | WIRE_WIDGET_FLAG[name] : bits, 0);

/** The channel as the bundle carries it. A lamp's numeric fields are left unset (producer rule):
 * whatever the document holds for them never reaches the wire. */
const compile_channel = (widget: GaugeInstance, channel: GaugeChannel): CompiledChannel => {
    if (widget.kind === "lamp") {
        return {
            label: channel.label,
            signal_name: channel.signal_name,
            source_unit: channel.source_unit,
            unit: null,
            gain: 0,
            offset: 0,
            minimum: 0,
            maximum: 0,
            decimals: 0,
            dirty_epsilon: 0,
            warn_lo: null,
            warn_hi: null,
            target: null,
            origin: null
        };
    }
    return {
        label: channel.label,
        signal_name: channel.signal_name,
        source_unit: channel.source_unit,
        unit: channel.unit,
        gain: channel.gain,
        offset: channel.offset,
        minimum: channel.scale.minimum,
        maximum: channel.scale.maximum,
        decimals: channel.scale.decimals,
        dirty_epsilon: channel.scale.dirty_epsilon,
        warn_lo: channel.warn_lo,
        warn_hi: channel.warn_hi,
        target: channel.target,
        origin: channel.origin
    };
};

const compile_widget = (widget: GaugeInstance, style_index: number): CompiledGaugeWidget => ({
    kind: widget.kind,
    style_index,
    bounds: { ...widget.bounds },
    channel_count: widget.channels.length,
    variant: widget.variant,
    flags: flags_of(widget.flags),
    param: widget.param,
    reference_point_count: widget.reference_run.length
});

const compile_signal_dependencies = (
    document: DisplayDocument,
    signals: readonly SignalCatalogEntry[]
): readonly CompiledSignalDependency[] => {
    const signal_by_name = new Map(signals.map((signal) => [signal.name, signal] as const));
    const names = new Set<string>();
    document.views.forEach((view) => {
        view.widgets.forEach((widget) => {
            widget.channels.forEach((channel) => names.add(channel.signal_name));
        });
    });

    return [...names]
        .sort(compare_text)
        .map((signal_name): CompiledSignalDependency => {
            const signal = signal_by_name.get(signal_name);
            if (signal === undefined) {
                return { signal_name, resolution: "unresolved" };
            }
            return {
                signal_name,
                resolution: "resolved",
                dictionary_unit: signal.unit,
                value_type: signal.type
            };
        });
};

const compile_ir = (document: DisplayDocument, options: DisplayCompileOptions): DisplayBundleIr => {
    const profiles: Readonly<Record<string, DisplayProfile>> = options.profiles ?? DISPLAY_PROFILES;
    const profile = profiles[document.display_profile_id]!;
    // Style names, IDs and palette IDs are authoring metadata. Equivalent styles are
    // canonicalized into one IR style, so changing only editor metadata cannot affect the
    // device-facing representation, and they are sorted by their wire values. Unused library
    // styles remain in the editable document but do not consume device records.
    const used_style_ids = new Set(
        document.views.flatMap((view) => view.widgets.map((widget) => widget.style_id))
    );
    const used_styles = document.styles.filter((style) => used_style_ids.has(style.id));
    const styles_by_key = new Map<string, CompiledGaugeStyle>();
    used_styles.forEach((style) => {
        const key = compiled_style_key(style);
        if (!styles_by_key.has(key)) {
            styles_by_key.set(key, compile_style(style));
        }
    });
    const sorted_style_entries = [...styles_by_key.entries()].sort(([, left], [, right]) => compare_styles(left, right));
    const styles = sorted_style_entries.map(([, style]) => style);
    const style_index_by_key = new Map(sorted_style_entries.map(([key], index) => [key, index] as const));
    // The first record of an ID is the one a widget names; validation refuses a duplicate.
    const style_index_by_id = new Map<string, number>();
    used_styles.forEach((style) => {
        if (!style_index_by_id.has(style.id)) {
            style_index_by_id.set(style.id, style_index_by_key.get(compiled_style_key(style))!);
        }
    });

    // View order is local swipe/navigation order. Widget order is layer/z-order. Both are
    // authored semantics and therefore deliberately remain in source-array order, and each
    // view's channels and reference points follow its widgets' order (producer rule).
    const views: CompiledDisplayView[] = document.views.map((view) => ({
        name: view.name,
        widgets: view.widgets.map((widget) => compile_widget(widget, style_index_by_id.get(widget.style_id)!)),
        channels: view.widgets.flatMap((widget) => widget.channels.map((channel) => compile_channel(widget, channel))),
        reference_points: view.widgets.flatMap((widget) => widget.reference_run.map((point) => ({ x: point.x, y: point.y })))
    }));
    const default_view_index = document.views.findIndex((view) => view.id === document.default_view_id);
    const signal_dependencies = compile_signal_dependencies(document, options.signals);
    const widget_count = views.reduce((total, view) => total + view.widgets.length, 0);
    const channel_count = views.reduce((total, view) => total + view.channels.length, 0);
    const max_widgets_in_view = views.reduce((maximum, view) => Math.max(maximum, view.widgets.length), 0);
    const max_channels_in_view = views.reduce((maximum, view) => Math.max(maximum, view.channels.length), 0);
    const area = (widget: CompiledGaugeWidget): number => widget.bounds.width * widget.bounds.height;
    const view_widget_areas = views.map((view) => view.widgets.reduce((total, widget) => total + area(widget), 0));
    const total_widget_area_pixels = view_widget_areas.reduce((total, value) => total + value, 0);
    const max_view_widget_area_pixels = view_widget_areas.reduce((maximum, value) => Math.max(maximum, value), 0);
    const max_single_widget_area_pixels = views.reduce(
        (maximum, view) => view.widgets.reduce((view_maximum, widget) => Math.max(view_maximum, area(widget)), maximum),
        0
    );

    return {
        format: DISPLAY_BUNDLE_IR_FORMAT,
        display_profile_id: document.display_profile_id,
        follow_group: document.follow_group,
        default_view_index,
        brightness_percent: options.brightness_percent ?? 0,
        styles,
        views,
        signal_dependencies,
        summary: {
            style_count: styles.length,
            view_count: views.length,
            widget_count,
            max_widgets_in_view,
            channel_count,
            max_channels_in_view,
            signal_dependency_count: signal_dependencies.length,
            panel_pixels: profile.width_px * profile.height_px,
            total_widget_area_pixels,
            max_view_widget_area_pixels,
            max_single_widget_area_pixels,
            estimated_static_structure_units:
                styles.length + views.length + widget_count + channel_count + signal_dependencies.length
        }
    };
};

export const compile_display_document = (
    document: DisplayDocument,
    options: DisplayCompileOptions
): DisplayCompileResult => {
    const validation_options: DisplayValidationOptions = {
        signals: options.signals,
        ...(options.profiles === undefined ? {} : { profiles: options.profiles })
    };
    const validation = validate_display_document(document, validation_options);
    if (!validation.valid) {
        return { ok: false, issues: validation.issues };
    }
    return {
        ok: true,
        ir: compile_ir(document, options),
        // Warnings, including unresolved future signals, are intentionally retained for UI.
        issues: validation.issues
    };
};
