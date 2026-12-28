import { identity_display_unit } from "./gauge_enums";
import {
    DISPLAY_DOCUMENT_FORMAT,
    type DisplayDocument,
    type GaugeChannel,
    type GaugeColors,
    type GaugeInstance,
    type GaugeKind,
    type GaugeScale,
    type GaugeStyle,
    type PixelBounds,
    type SignalCatalogEntry,
    type WidgetFlags
} from "./model";
import { DISPLAY_PROFILE_IDS, get_display_profile, type DisplayProfileId } from "./profiles";

/** `rounded_ring`'s palettes, as `schema/gauge_styles/rounded_ring/style.json` gives them, in its
 * order: the first is the style's dark default. `firmware_parity.test.ts` holds them to it. */
const ROUNDED_RING_PALETTES: readonly {
    palette_id: string;
    name: string;
    font_id: GaugeStyle["font_id"];
    light_face: boolean;
    colors: GaugeColors;
}[] = [
    {
        palette_id: "activity_rings",
        name: "Activity rings",
        font_id: "nunito_800",
        light_face: false,
        colors: {
            background_rgb: 0x000000,
            foreground_rgb: 0xffffff,
            accent_rgb: 0xfa114f,
            muted_rgb: 0xa0a0a6,
            warning_rgb: 0xffd60a,
            track_rgb: 0x370411,
            accent2_rgb: 0xa6ff00
        }
    },
    {
        palette_id: "soft_slate",
        name: "Soft slate",
        font_id: "outfit_500",
        light_face: false,
        colors: {
            background_rgb: 0x1d242d,
            foreground_rgb: 0xeaf0f6,
            accent_rgb: 0x7cc4ff,
            muted_rgb: 0x9aa9ba,
            warning_rgb: 0xff6b6b,
            track_rgb: 0x3b4756,
            accent2_rgb: 0xffb4a2
        }
    },
    {
        palette_id: "infograph",
        name: "Infograph",
        font_id: "inter_600",
        light_face: false,
        colors: {
            background_rgb: 0x000000,
            foreground_rgb: 0xffffff,
            accent_rgb: 0xff9f0a,
            muted_rgb: 0xa6a6a6,
            warning_rgb: 0xff375f,
            track_rgb: 0x222222,
            accent2_rgb: 0x30d5c8
        }
    },
    {
        palette_id: "ice",
        name: "Ice",
        font_id: "manrope_700",
        light_face: true,
        colors: {
            background_rgb: 0xffffff,
            foreground_rgb: 0x0f2540,
            accent_rgb: 0x0a84ff,
            muted_rgb: 0x566b82,
            warning_rgb: 0xe0245e,
            track_rgb: 0xd2dce7,
            accent2_rgb: 0x0f2540
        }
    }
];

/** The value font of `rounded_ring`'s first palette: what a migrated format 1 style takes. */
export const ROUNDED_RING_DEFAULT_FONT: GaugeStyle["font_id"] = "nunito_800";

/** One style record per `rounded_ring` palette. Any widget kind may use any of them. */
export const BUILT_IN_GAUGE_STYLES: readonly GaugeStyle[] = ROUNDED_RING_PALETTES.map((palette) => ({
    id: `rounded-ring-${palette.palette_id.replaceAll("_", "-")}`,
    name: `Rounded ring · ${palette.name}`,
    gauge_style: "rounded_ring",
    palette_id: palette.palette_id,
    font_id: palette.font_id,
    colors: { ...palette.colors },
    light_face: palette.light_face
}));

/** The style a new widget takes: `rounded_ring`'s dark default. */
export const DEFAULT_GAUGE_STYLE_ID = BUILT_IN_GAUGE_STYLES[0]?.id ?? "";

/** What a new widget of `kind` shows: its value and label, or a lamp's label. */
export const default_widget_flags = (kind: GaugeKind): WidgetFlags => ({
    show_value: kind !== "lamp",
    show_label: true,
    show_peak: false,
    show_level_bar: false
});

/** A lamp channel: a bool signal and a label. Its numeric fields are never written. */
const LAMP_SCALE: GaugeScale = { minimum: 0, maximum: 0, decimals: 0, dirty_epsilon: 0 };

/**
 * A channel that shows `signal` in its own dictionary unit, gain 1 and offset 0, with `scale`. A
 * lamp's channel takes no unit or scale. A unit the display table lacks leaves `unit` null, which
 * validation reports until a unit is chosen.
 */
export const identity_channel = (
    kind: GaugeKind,
    label: string,
    signal: Pick<SignalCatalogEntry, "name" | "unit">,
    scale: GaugeScale
): GaugeChannel => ({
    label,
    signal_name: signal.name,
    source_unit: signal.unit,
    unit: kind === "lamp" ? null : identity_display_unit(signal.unit),
    gain: 1,
    offset: 0,
    scale: kind === "lamp" ? { ...LAMP_SCALE } : { ...scale },
    warn_lo: null,
    warn_hi: null,
    target: null,
    origin: null
});

export interface SingleChannelWidgetOptions {
    id: string;
    kind: GaugeKind;
    label: string;
    signal_name: string;
    /** The dictionary unit the signal is in; the channel shows it unchanged. */
    source_unit: string;
    scale: GaugeScale;
    bounds: PixelBounds;
    style_id?: string;
}

/** A widget of one channel that shows its signal in the signal's own unit: what a format 1
 * widget was, and what the editor places. */
export const single_channel_widget = (options: SingleChannelWidgetOptions): GaugeInstance => ({
    id: options.id,
    kind: options.kind,
    style_id: options.style_id ?? DEFAULT_GAUGE_STYLE_ID,
    bounds: { ...options.bounds },
    variant: 0,
    flags: default_widget_flags(options.kind),
    param: 0,
    channels: [identity_channel(options.kind, options.label, { name: options.signal_name, unit: options.source_unit }, options.scale)],
    reference_run: []
});

export interface NewDisplayDocumentOptions {
    id: string;
    name: string;
    display_profile_id?: DisplayProfileId;
}

export const create_display_document = (options: NewDisplayDocumentOptions): DisplayDocument => {
    const display_profile_id =
        options.display_profile_id ?? DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601;
    if (get_display_profile(display_profile_id) === undefined) {
        throw new Error(`unknown built-in display profile: ${display_profile_id}`);
    }

    return {
        format: DISPLAY_DOCUMENT_FORMAT,
        revision: 1,
        id: options.id,
        name: options.name,
        display_profile_id,
        default_view_id: "view-1",
        follow_group: false,
        styles: BUILT_IN_GAUGE_STYLES.map((style) => ({
            ...style,
            colors: { ...style.colors }
        })),
        views: [
            {
                id: "view-1",
                name: "Main",
                widgets: []
            }
        ]
    };
};
