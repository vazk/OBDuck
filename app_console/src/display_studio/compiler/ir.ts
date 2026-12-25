// This is a normalized compiler intermediate representation, a compiler form and not the wire
// (D-094). Its styles, views and widgets are exactly what display bundle format 1 carries, in the
// order it carries them; `encode.ts` adds the target (device, hardware, display profile and
// dictionary hash) and writes `obduck.display.DisplayBundle`. The signal dependencies and the
// summary stay on the Console.

import type { GaugeColors, GaugeKind, GaugeScale, PixelBounds, SignalValueType } from "../domain/model";

export const DISPLAY_BUNDLE_IR_FORMAT = "obduck/display-bundle-ir/v1" as const;

export interface CompiledGaugeStyle {
    kind: GaugeKind;
    colors: GaugeColors;
}

export interface CompiledSignalBinding {
    // Signal names remain the dictionary contract. Compiler output never substitutes slots.
    signal_name: string;
    expected_unit: string;
}

export interface CompiledGaugeWidget {
    kind: GaugeKind;
    style_index: number;
    label: string;
    signal: CompiledSignalBinding;
    scale: GaugeScale;
    bounds: PixelBounds;
}

export interface CompiledDisplayView {
    name: string;
    widgets: readonly CompiledGaugeWidget[];
}

export interface CompiledSignalDependency {
    signal_name: string;
    resolution: "resolved" | "unresolved";
    dictionary_unit?: string;
    value_type?: SignalValueType;
}

export interface DisplayBundleIrSummary {
    style_count: number;
    view_count: number;
    widget_count: number;
    max_widgets_in_view: number;
    signal_dependency_count: number;

    panel_pixels: number;
    // Rectangle areas intentionally count overlaps; these are conservative dirty-region
    // planning figures, not a claim about the renderer's final invalidated pixels.
    total_widget_area_pixels: number;
    max_view_widget_area_pixels: number;
    max_single_widget_area_pixels: number;

    // Abstract structural-record units: styles + views + widgets + dependencies. This is a
    // bounded planning estimate only; it does not claim encoded bytes or decoded memory use.
    estimated_static_structure_units: number;
}

export interface DisplayBundleIr {
    format: typeof DISPLAY_BUNDLE_IR_FORMAT;
    display_profile_id: string;
    follow_group: boolean;
    default_view_index: number;
    styles: readonly CompiledGaugeStyle[];
    views: readonly CompiledDisplayView[];
    signal_dependencies: readonly CompiledSignalDependency[];
    summary: DisplayBundleIrSummary;
}
