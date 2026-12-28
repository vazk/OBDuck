// Editable Gauge UX documents are application data, not executable content.
//
// This is the Console's in-memory authoring model, not the wire. The wire is display bundle
// format 2, `obduck.display.DisplayBundleV2` in `schema/display.proto` (D-100): the compiler turns
// a document into `obduck/display-bundle-ir/v2` and `compiler/encode.ts` turns that, with its
// target, into bundle bytes. IDs, the names of styles and palettes, a widget's catalogue type and
// the document's own name are authoring metadata and never reach a Gauge. How a style draws a
// kind is compiled into the firmware from `schema/gauge_styles/<style_id>/style.json`; the
// document names the style and carries its palette.
//
// A document saved as `obduck/display-document/v1` (format 1's model) is migrated on load by
// `migrate.ts`; nothing writes v1 any more.

import type { DisplayUnitId, GaugeKind, GaugeStyleId, ValueFontId } from "./gauge_enums";

export type { DisplayUnitId, GaugeKind, GaugeStyleId, ValueFontId } from "./gauge_enums";

export const DISPLAY_DOCUMENT_FORMAT = "obduck/display-document/v2" as const;

export interface PixelBounds {
    x: number;
    y: number;
    width: number;
    height: number;
}

/** A palette's seven colour roles, each 24-bit RGB. */
export interface GaugeColors {
    background_rgb: number;
    foreground_rgb: number;
    accent_rgb: number;
    muted_rgb: number;
    warning_rgb: number;
    track_rgb: number;
    accent2_rgb: number;
}

/**
 * A style record: one compiled style in one palette. Every widget that names it shares it, and a
 * widget may name any style whatever its kind (D-100).
 */
export interface GaugeStyle {
    id: string;
    name: string;
    /** The compiled style, `style_id` in `schema/gauge_styles/index.json`. */
    gauge_style: GaugeStyleId;
    /** The palette the colours came from. Authoring metadata: the bundle carries the colours. */
    palette_id: string;
    /** The palette's value typeface. */
    font_id: ValueFontId;
    colors: GaugeColors;
    /** A light face, for which the firmware caps brightness. */
    light_face: boolean;
}

export interface GaugeScale {
    minimum: number;
    maximum: number;
    decimals: number;
    /** The smallest change, in the display unit, that repaints the widget. */
    dirty_epsilon: number;
}

/**
 * One signal on a widget. The Gauge shows `gain × value + offset` in `unit`, and the scale,
 * thresholds, target and origin are in that display unit.
 */
export interface GaugeChannel {
    label: string;

    // Invariant 8: layouts bind to the dictionary's stable signal name, never a slot.
    signal_name: string;

    // The dictionary unit the conversion was written for. Required: a known signal in another
    // unit refuses the install, and after a later dictionary change makes the channel
    // UNAVAILABLE, so the gain is never applied to a unit it was not written for (D-100).
    source_unit: string;

    /** The display unit; null on a `lamp` channel, which has none. */
    unit: DisplayUnitId | null;
    gain: number;
    offset: number;
    scale: GaugeScale;

    // Optional, null when unset. Thresholds go on every kind but `lamp` and `gforce` (and on a
    // `columns` widget's channel 0 only); target and origin on `dial`, `bar` and `dual`.
    warn_lo: number | null;
    warn_hi: number | null;
    target: number | null;
    origin: number | null;
}

/** What a widget shows besides its indicator. The compiler writes these as `WidgetFlag` bits. */
export interface WidgetFlags {
    show_value: boolean;
    show_label: boolean;
    show_peak: boolean;
    show_level_bar: boolean;
}

/** A point of an `xy` reference run, in the display units of its widget's two channels. */
export interface ReferencePoint {
    x: number;
    y: number;
}

/**
 * The predefined gauge a widget belongs to while it is one (EDITOR_NOTES, "Two modes"). The
 * widgets one catalogue type built share its `id`; `type_channels` maps each of the widget's
 * channels to the type channel it shows, so a measurement or unit chosen for a type channel is
 * written to every widget that shows it (the rim-ring recipe shows its rim channel twice).
 * "Customise" removes it and keeps `type_ref`. Authoring metadata: it never reaches a Gauge.
 */
export interface TypeGroup {
    id: string;
    type_channels: readonly number[];
}

/**
 * Where an `xy` widget's reference run came from, so the Console rebuilds it from the session
 * when a unit or a scale changes (EDITOR_NOTES, "The xy reference run"). Times are the
 * recording's `console_ms`. Authoring metadata: it never reaches a Gauge.
 */
export interface ReferenceRunSource {
    recording_id: string;
    start_ms: number;
    end_ms: number;
}

export interface GaugeInstance {
    id: string;
    kind: GaugeKind;
    style_id: string;
    bounds: PixelBounds;
    /** `dial`: 0 is a 270° sweep, 1 a 180° one. `bar`: 0 horizontal, 1 vertical. Otherwise 0. */
    variant: number;
    flags: WidgetFlags;
    /** `strip`: its window in seconds; `gforce`: its trail in samples; 0 is the default. */
    param: number;
    /** 1 for `dial`, `number`, `bar`, `strip` and `lamp`; 2 for `dual`, `gforce` and `xy`; 2 to 8
     * for `columns`. */
    channels: readonly GaugeChannel[];
    /** `xy` only: up to 51 points, x not decreasing, built by the Console from a recording. */
    reference_run: readonly ReferencePoint[];
    /** The catalogue type the widget was made from, when it was. Authoring metadata. */
    type_ref?: string;
    /** Present while the widget is part of a predefined gauge; see `TypeGroup`. */
    type_group?: TypeGroup;
    /** `xy` only: the session its reference run was built from. */
    reference_source?: ReferenceRunSource;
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

/** A widget's label: its first channel's, which is the only one a single-channel kind has. */
export const widget_label = (widget: GaugeInstance): string => widget.channels[0]?.label ?? "";

export const clone_channel = (channel: GaugeChannel): GaugeChannel => ({ ...channel, scale: { ...channel.scale } });

export const clone_widget = (widget: GaugeInstance): GaugeInstance => ({
    ...widget,
    bounds: { ...widget.bounds },
    flags: { ...widget.flags },
    channels: widget.channels.map(clone_channel),
    reference_run: widget.reference_run.map((point) => ({ ...point })),
    ...(widget.type_group === undefined ? {} : { type_group: { ...widget.type_group, type_channels: [...widget.type_group.type_channels] } }),
    ...(widget.reference_source === undefined ? {} : { reference_source: { ...widget.reference_source } })
});

/** A deep copy: no array or object of the result is shared with `document`. */
export const clone_display_document = (document: DisplayDocument): DisplayDocument => ({
    ...document,
    styles: document.styles.map((style) => ({ ...style, colors: { ...style.colors } })),
    views: document.views.map((view) => ({ ...view, widgets: view.widgets.map(clone_widget) }))
});
