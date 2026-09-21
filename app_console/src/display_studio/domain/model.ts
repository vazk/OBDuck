// Editable Gauge UX documents are application data, not executable content.
//
// This is the Console's in-memory authoring model. It is deliberately not the DisplayBundle
// wire format: that format and its renderer ABI still require an explicit project decision.

export const DISPLAY_DOCUMENT_FORMAT = "obduck/display-document/v1" as const;

export type GaugeKind = "dial" | "number" | "bar" | "lamp";

export interface PixelBounds {
    x: number;
    y: number;
    width: number;
    height: number;
}

export interface GaugeColors {
    background_rgb: number;
    foreground_rgb: number;
    accent_rgb: number;
    muted_rgb: number;
    warning_rgb: number;
}

export interface GaugeStyle {
    id: string;
    name: string;
    kind: GaugeKind;
    colors: GaugeColors;
}

export interface SignalBinding {
    // Invariant 8: layouts bind to the dictionary's stable signal name, never a slot.
    signal_name: string;

    // Empty means that the widget accepts and displays the dictionary unit. A non-empty value
    // is a safety assertion and must match the active dictionary exactly.
    expected_unit: string;
}

export interface GaugeScale {
    minimum: number;
    maximum: number;
    decimals: number;
    dirty_epsilon: number;
}

export interface GaugeInstance {
    id: string;
    kind: GaugeKind;
    style_id: string;
    label: string;
    signal: SignalBinding;
    scale: GaugeScale;
    bounds: PixelBounds;
}

export interface DisplayView {
    id: string;
    name: string;
    widgets: readonly GaugeInstance[];
}

export interface DisplayDocument {
    format: typeof DISPLAY_DOCUMENT_FORMAT;
    revision: number;
    id: string;
    name: string;
    display_profile_id: string;
    default_view_id: string;
    follow_group: boolean;
    styles: readonly GaugeStyle[];
    views: readonly DisplayView[];
}

export type SignalValueType = "f32" | "bool";

// Kept structural so the generated signal dictionary can be supplied without copying it into a
// second application-owned representation.
export interface SignalCatalogEntry {
    name: string;
    unit: string;
    type: SignalValueType;
}
