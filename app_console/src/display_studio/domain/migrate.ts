// Reading a saved document: `obduck/display-document/v2` as it is, and v1, format 1's model,
// migrated to v2 (D-100). Saved projects, autosaved drafts and exported files keep working: the
// Console recompiles every layout from its saved document, so nothing older than the document
// itself needs to survive.
//
// A v1 widget had one signal, one scale and a label. It becomes one channel that shows the
// signal unchanged: gain 1, offset 0, `source_unit` the widget's `expected_unit` or, when that was
// empty (accept the dictionary's unit), the dictionary's unit for the signal, and the display unit
// that shows that unit as it is. A v1 style had a kind and five colours. It becomes a
// `rounded_ring` style with those five, `track` from `muted`, `accent2` from `foreground`, and the
// value font of `rounded_ring`'s first palette. Format 2 ties no style to a kind.
//
// What cannot be migrated is left for validation to report, never guessed: a widget whose
// signal had no expected unit and is not in the dictionary gets no source unit, and a unit the
// display table lacks gets no display unit.

import { ROUNDED_RING_DEFAULT_FONT, default_widget_flags } from "./defaults";
import { identity_display_unit } from "./gauge_enums";
import {
    DISPLAY_DOCUMENT_FORMAT,
    type DisplayDocument,
    type GaugeInstance,
    type GaugeScale,
    type GaugeStyle,
    type PixelBounds,
    type SignalCatalogEntry
} from "./model";

export const DISPLAY_DOCUMENT_FORMAT_V1 = "obduck/display-document/v1" as const;

/** The palette ID of a migrated style: its colours are the v1 document's own, from no catalogue
 * palette. */
export const MIGRATED_PALETTE_ID = "custom";

/** Format 1's document, as v1 saved it. */
export interface DisplayDocumentV1 {
    format: typeof DISPLAY_DOCUMENT_FORMAT_V1;
    revision: number;
    id: string;
    name: string;
    display_profile_id: string;
    default_view_id: string;
    follow_group: boolean;
    styles: readonly {
        id: string;
        name: string;
        kind: string;
        colors: {
            background_rgb: number;
            foreground_rgb: number;
            accent_rgb: number;
            muted_rgb: number;
            warning_rgb: number;
        };
    }[];
    views: readonly {
        id: string;
        name: string;
        widgets: readonly {
            id: string;
            kind: string;
            style_id: string;
            label: string;
            signal: { signal_name: string; expected_unit: string };
            scale: GaugeScale;
            bounds: PixelBounds;
        }[];
    }[];
}

const migrate_style = (style: DisplayDocumentV1["styles"][number]): GaugeStyle => ({
    id: style.id,
    name: style.name,
    gauge_style: "rounded_ring",
    palette_id: MIGRATED_PALETTE_ID,
    font_id: ROUNDED_RING_DEFAULT_FONT,
    colors: {
        background_rgb: style.colors.background_rgb,
        foreground_rgb: style.colors.foreground_rgb,
        accent_rgb: style.colors.accent_rgb,
        muted_rgb: style.colors.muted_rgb,
        warning_rgb: style.colors.warning_rgb,
        track_rgb: style.colors.muted_rgb,
        accent2_rgb: style.colors.foreground_rgb
    },
    light_face: false
});

const migrate_widget = (
    widget: DisplayDocumentV1["views"][number]["widgets"][number],
    unit_by_signal: ReadonlyMap<string, string>
): GaugeInstance => {
    // A v1 kind is one of format 1's four, which format 2 keeps with the same names. Anything
    // else is carried as it is, and validation refuses it.
    const kind = widget.kind as GaugeInstance["kind"];
    const source_unit = widget.signal.expected_unit !== ""
        ? widget.signal.expected_unit
        : unit_by_signal.get(widget.signal.signal_name) ?? "";
    return {
        id: widget.id,
        kind,
        style_id: widget.style_id,
        bounds: { ...widget.bounds },
        variant: 0,
        flags: default_widget_flags(kind),
        param: 0,
        channels: [{
            label: widget.label,
            signal_name: widget.signal.signal_name,
            source_unit,
            unit: kind === "lamp" ? null : identity_display_unit(source_unit),
            gain: 1,
            offset: 0,
            scale: { ...widget.scale },
            warn_lo: null,
            warn_hi: null,
            target: null,
            origin: null
        }],
        reference_run: []
    };
};

/** A v1 document as v2. `signals` is the dictionary whose units fill an empty expected unit. */
export const migrate_v1_document = (
    document: DisplayDocumentV1,
    signals: readonly SignalCatalogEntry[] = []
): DisplayDocument => {
    const unit_by_signal = new Map(signals.map((signal) => [signal.name, signal.unit] as const));
    return {
        format: DISPLAY_DOCUMENT_FORMAT,
        revision: document.revision,
        id: document.id,
        name: document.name,
        display_profile_id: document.display_profile_id,
        default_view_id: document.default_view_id,
        follow_group: document.follow_group,
        styles: document.styles.map(migrate_style),
        views: document.views.map((view) => ({
            id: view.id,
            name: view.name,
            widgets: view.widgets.map((widget) => migrate_widget(widget, unit_by_signal))
        }))
    };
};

/**
 * A document read from storage or a file, as v2: v1 is migrated, and anything else is returned
 * as it is, for validation to refuse by its format.
 */
export const read_display_document = (value: unknown, signals: readonly SignalCatalogEntry[] = []): DisplayDocument => {
    const format = typeof value === "object" && value !== null ? (value as { format?: unknown }).format : undefined;
    if (format === DISPLAY_DOCUMENT_FORMAT_V1) {
        return migrate_v1_document(value as DisplayDocumentV1, signals);
    }
    return value as DisplayDocument;
};
