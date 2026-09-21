import type {
    DisplayDocument,
    GaugeInstance,
    GaugeStyle,
    SignalCatalogEntry
} from "../domain/model";
import { DISPLAY_PROFILES, type DisplayProfile } from "../domain/profiles";
import {
    validate_display_document,
    type DisplayValidationIssue,
    type DisplayValidationOptions
} from "../domain/validation";
import {
    DISPLAY_BUNDLE_IR_FORMAT,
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

const style_key = (style: GaugeStyle): string =>
    JSON.stringify([
        style.kind,
        style.colors.background_rgb,
        style.colors.foreground_rgb,
        style.colors.accent_rgb,
        style.colors.muted_rgb,
        style.colors.warning_rgb
    ]);

const compile_style = (style: GaugeStyle): CompiledGaugeStyle => ({
    kind: style.kind,
    colors: { ...style.colors }
});

const compile_widget = (widget: GaugeInstance, style_index: number): CompiledGaugeWidget => ({
    kind: widget.kind,
    style_index,
    label: widget.label,
    signal: { ...widget.signal },
    scale: { ...widget.scale },
    bounds: { ...widget.bounds }
});

const compile_signal_dependencies = (
    document: DisplayDocument,
    signals: readonly SignalCatalogEntry[]
): readonly CompiledSignalDependency[] => {
    const signal_by_name = new Map(signals.map((signal) => [signal.name, signal] as const));
    const names = new Set<string>();
    document.views.forEach((view) => {
        view.widgets.forEach((widget) => {
            names.add(widget.signal.signal_name);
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
    // Style names and IDs are authoring metadata. Equivalent styles are canonicalized into one
    // IR style so changing only editor IDs cannot affect the device-facing representation.
    // Unused library styles remain in the editable document but do not consume device records.
    const used_style_ids = new Set(
        document.views.flatMap((view) => view.widgets.map((widget) => widget.style_id))
    );
    const styles_by_key = new Map<string, CompiledGaugeStyle>();
    document.styles.filter((style) => used_style_ids.has(style.id)).forEach((style) => {
        const key = style_key(style);
        if (!styles_by_key.has(key)) {
            styles_by_key.set(key, compile_style(style));
        }
    });
    const sorted_style_entries = [...styles_by_key.entries()].sort(([left], [right]) => compare_text(left, right));
    const styles = sorted_style_entries.map(([, style]) => style);
    const style_index_by_key = new Map(sorted_style_entries.map(([key], index) => [key, index] as const));
    const style_index_by_id = new Map(
        document.styles
            .filter((style) => used_style_ids.has(style.id))
            .map((style) => [style.id, style_index_by_key.get(style_key(style))!] as const)
    );

    // View order is local swipe/navigation order. Widget order is layer/z-order. Both are
    // authored semantics and therefore deliberately remain in source-array order.
    const views = document.views.map((view) => ({
        name: view.name,
        widgets: view.widgets.map((widget) => compile_widget(widget, style_index_by_id.get(widget.style_id)!))
    }));
    const default_view_index = document.views.findIndex((view) => view.id === document.default_view_id);
    const signal_dependencies = compile_signal_dependencies(document, options.signals);
    const widget_count = views.reduce((total, view) => total + view.widgets.length, 0);
    const max_widgets_in_view = views.reduce(
        (maximum, view) => Math.max(maximum, view.widgets.length),
        0
    );
    const view_widget_areas = views.map((view) =>
        view.widgets.reduce(
            (total, widget) => total + widget.bounds.width * widget.bounds.height,
            0
        )
    );
    const total_widget_area_pixels = view_widget_areas.reduce((total, area) => total + area, 0);
    const max_view_widget_area_pixels = view_widget_areas.reduce((maximum, area) => Math.max(maximum, area), 0);
    const max_single_widget_area_pixels = views.reduce(
        (maximum, view) =>
            view.widgets.reduce(
                (view_maximum, widget) => Math.max(view_maximum, widget.bounds.width * widget.bounds.height),
                maximum
            ),
        0
    );

    return {
        format: DISPLAY_BUNDLE_IR_FORMAT,
        display_profile_id: document.display_profile_id,
        follow_group: document.follow_group,
        default_view_index,
        styles,
        views,
        signal_dependencies,
        summary: {
            style_count: styles.length,
            view_count: views.length,
            widget_count,
            max_widgets_in_view,
            signal_dependency_count: signal_dependencies.length,
            panel_pixels: profile.width_px * profile.height_px,
            total_widget_area_pixels,
            max_view_widget_area_pixels,
            max_single_widget_area_pixels,
            estimated_static_structure_units: styles.length + views.length + widget_count + signal_dependencies.length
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
