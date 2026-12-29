// This is a normalized compiler intermediate representation, a compiler form and not the wire
// (D-094, D-100). Its styles, views, widgets, channels and reference points are exactly what
// display bundle format 2 carries, in the order it carries them: each view's channels and
// reference points are flat lists in widget order, and each widget takes the next
// `channel_count` and `reference_point_count` of them. Names are the catalogue's IDs rather than
// wire numbers; `encode.ts` maps them, adds the target (device, hardware, display profile and
// dictionary hash) and writes `obduck.display.DisplayBundleV2`. The signal dependencies and the
// summary stay on the Console.

import type {
    DisplayUnitId,
    GaugeColors,
    GaugeKind,
    GaugeStyleId,
    PixelBounds,
    ReferencePoint,
    SignalValueType,
    ValueFontId
} from "../domain/model";

export const DISPLAY_BUNDLE_IR_FORMAT = "obduck/display-bundle-ir/v2" as const;

export interface CompiledGaugeStyle {
    gauge_style: GaugeStyleId;
    font_id: ValueFontId;
    colors: GaugeColors;
    light_face: boolean;
}

/** A channel as the bundle carries it. A `lamp` channel has no unit and every number 0 and
 * every optional field null: nothing numeric of it is written. */
export interface CompiledChannel {
    label: string;
    // Signal names remain the dictionary contract. Compiler output never substitutes slots.
    signal_name: string;
    source_unit: string;
    unit: DisplayUnitId | null;
    gain: number;
    offset: number;
    minimum: number;
    maximum: number;
    decimals: number;
    dirty_epsilon: number;
    warn_lo: number | null;
    warn_hi: number | null;
    target: number | null;
    origin: number | null;
}

export interface CompiledGaugeWidget {
    kind: GaugeKind;
    style_index: number;
    bounds: PixelBounds;
    channel_count: number;
    variant: number;
    /** `WidgetFlag` bits, computed from the document's choices. */
    flags: number;
    param: number;
    reference_point_count: number;
}

export interface CompiledDisplayView {
    name: string;
    widgets: readonly CompiledGaugeWidget[];
    channels: readonly CompiledChannel[];
    reference_points: readonly ReferencePoint[];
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
    channel_count: number;
    max_channels_in_view: number;
    signal_dependency_count: number;

    panel_pixels: number;
    // Rectangle areas intentionally count overlaps; these are conservative dirty-region
    // planning figures, not a claim about the renderer's final invalidated pixels.
    total_widget_area_pixels: number;
    max_view_widget_area_pixels: number;
    max_single_widget_area_pixels: number;

    // Abstract structural-record units: styles + views + widgets + channels + dependencies. This
    // is a bounded planning estimate only; it does not claim encoded bytes or decoded memory use.
    estimated_static_structure_units: number;
}

export interface DisplayBundleIr {
    format: typeof DISPLAY_BUNDLE_IR_FORMAT;
    display_profile_id: string;
    follow_group: boolean;
    default_view_index: number;
    /** The project's brightness, a compile option and not the document's (D-101): 0 for unset,
     * or 20 to 100. */
    brightness_percent: number;
    styles: readonly CompiledGaugeStyle[];
    views: readonly CompiledDisplayView[];
    signal_dependencies: readonly CompiledSignalDependency[];
    summary: DisplayBundleIrSummary;
}
