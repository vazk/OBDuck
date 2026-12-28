import { GAUGE_KINDS, type GaugeKind } from "./gauge_enums";
import type { DisplayDocument } from "./model";

/**
 * The panels a document is authored for: the 1.43 inch round board's two controllers (D-071),
 * display profiles 1 and 2. Format 2 also takes 5, the 1.75 inch board, which gets a profile here
 * once it is identified (D-100, GV10). The portrait 1.64 inch panels, 3 and 4, are no longer a
 * target and format 2 refuses them, so the Console no longer offers them.
 */
export const DISPLAY_PROFILE_IDS = {
    WAVESHARE_143_SH8601: "waveshare-s3-touch-amoled-1.43-sh8601",
    WAVESHARE_143_CO5300: "waveshare-s3-touch-amoled-1.43-co5300"
} as const;

/**
 * `obduck.display.DisplayProfile` in `schema/display.proto`. Values are permanent, and an unknown
 * one is refused, never mapped (D-094). Repeated as plain numbers so the renderer, which imports
 * this file, does not pull in the protobuf runtime; `firmware_parity.test.ts` holds them to the
 * generated enum. The portrait values stay listed: they are the wire's, and refused in format 2.
 */
export const WIRE_DISPLAY_PROFILE = {
    UNSPECIFIED: 0,
    WAVESHARE_143_SH8601: 1,
    WAVESHARE_143_CO5300: 2,
    WAVESHARE_164_CO5300_V1: 3,
    WAVESHARE_164_CO5300_V2: 4
} as const;

export type DisplayProfileId = (typeof DISPLAY_PROFILE_IDS)[keyof typeof DISPLAY_PROFILE_IDS];
export type PanelController = "sh8601" | "co5300";
export type PanelClipShape = "circle" | "rounded_rectangle";
export type PanelOrientation = "square" | "portrait";

export interface DisplayProfile {
    id: DisplayProfileId;
    /** The `display_profile` a bundle compiled for this panel carries (D-094). */
    wire_profile: number;
    product_name: string;
    hardware_revision: string;
    panel_controller: PanelController;
    touch_controller: "ft3168";
    width_px: number;
    height_px: number;
    clip_shape: PanelClipShape;
    orientation: PanelOrientation;
    max_widgets_per_view: number;
    supported_widget_kinds: readonly GaugeKind[];
}

const make_profile = (
    id: DisplayProfileId,
    wire_profile: number,
    product_name: string,
    hardware_revision: string,
    panel_controller: PanelController,
    width_px: number,
    height_px: number,
    clip_shape: PanelClipShape,
    orientation: PanelOrientation
): DisplayProfile => ({
    id,
    wire_profile,
    product_name,
    hardware_revision,
    panel_controller,
    touch_controller: "ft3168",
    width_px,
    height_px,
    clip_shape,
    orientation,
    // Matches ViewV2.widgets max_count in schema/display.options. Changing it is a new bundle
    // format (D-094).
    max_widgets_per_view: 8,
    supported_widget_kinds: GAUGE_KINDS
});

export const DISPLAY_PROFILES: Readonly<Record<DisplayProfileId, DisplayProfile>> = {
    [DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601]: make_profile(
        DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601,
        WIRE_DISPLAY_PROFILE.WAVESHARE_143_SH8601,
        "Waveshare ESP32-S3 Touch AMOLED 1.43",
        "SH8601",
        "sh8601",
        466,
        466,
        "circle",
        "square"
    ),
    [DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300]: make_profile(
        DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300,
        WIRE_DISPLAY_PROFILE.WAVESHARE_143_CO5300,
        "Waveshare ESP32-S3 Touch AMOLED 1.43",
        "CO5300",
        "co5300",
        466,
        466,
        "circle",
        "square"
    )
};

export const get_display_profile = (id: string): DisplayProfile | undefined => {
    return DISPLAY_PROFILES[id as DisplayProfileId];
};

/** The profile a bundle's `display_profile` names, or undefined for 0 or an unknown value. */
export const get_display_profile_for_wire = (
    wire_profile: number,
    profiles: Readonly<Record<string, DisplayProfile>> = DISPLAY_PROFILES
): DisplayProfile | undefined => {
    return Object.values(profiles).find((profile) => profile.wire_profile === wire_profile);
};

/**
 * Whether a document authored for one profile compiles for the other unchanged: the same width,
 * height and clip shape (D-094). Geometry is all a bundle depends on, so one document
 * serves both 1.43 controllers. The profiles stay distinct identities (D-067, D-071), and a
 * Gauge still installs only a bundle that names its own panel.
 */
export const profiles_share_geometry = (left: DisplayProfile, right: DisplayProfile): boolean =>
    left.width_px === right.width_px &&
    left.height_px === right.height_px &&
    left.clip_shape === right.clip_shape;

/**
 * The document retargeted to another profile, for a Gauge whose panel is not the one it was
 * authored for. Only between profiles that share geometry: anything else would move or clip
 * widgets the author placed, so it is refused rather than guessed at.
 */
export const retarget_display_document = (
    document: DisplayDocument,
    display_profile_id: string,
    profiles: Readonly<Record<string, DisplayProfile>> = DISPLAY_PROFILES
): DisplayDocument => {
    const from = profiles[document.display_profile_id];
    const to = profiles[display_profile_id];
    if (from === undefined || to === undefined) {
        throw new Error(
            `cannot retarget from '${document.display_profile_id}' to '${display_profile_id}': unknown profile`
        );
    }
    if (!profiles_share_geometry(from, to)) {
        throw new Error(
            `cannot retarget from '${from.id}' to '${to.id}': ` +
                `${String(from.width_px)} x ${String(from.height_px)} ${from.clip_shape} is not ` +
                `${String(to.width_px)} x ${String(to.height_px)} ${to.clip_shape}`
        );
    }
    return { ...document, display_profile_id: to.id };
};
