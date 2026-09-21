import type { GaugeKind } from "./model";

export const DISPLAY_PROFILE_IDS = {
    WAVESHARE_143_SH8601: "waveshare-s3-touch-amoled-1.43-sh8601",
    WAVESHARE_143_CO5300: "waveshare-s3-touch-amoled-1.43-co5300",
    WAVESHARE_164_CO5300_V1: "waveshare-s3-touch-amoled-1.64-co5300-v1",
    WAVESHARE_164_CO5300_V2: "waveshare-s3-touch-amoled-1.64-co5300-v2"
} as const;

export type DisplayProfileId = (typeof DISPLAY_PROFILE_IDS)[keyof typeof DISPLAY_PROFILE_IDS];
export type PanelController = "sh8601" | "co5300";
export type PanelClipShape = "circle" | "rounded_rectangle";
export type PanelOrientation = "square" | "portrait";

export interface DisplayProfile {
    id: DisplayProfileId;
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

const ALL_WIDGET_KINDS: readonly GaugeKind[] = ["dial", "number", "bar", "lamp"];

const make_profile = (
    id: DisplayProfileId,
    product_name: string,
    hardware_revision: string,
    panel_controller: PanelController,
    width_px: number,
    height_px: number,
    clip_shape: PanelClipShape,
    orientation: PanelOrientation
): DisplayProfile => ({
    id,
    product_name,
    hardware_revision,
    panel_controller,
    touch_controller: "ft3168",
    width_px,
    height_px,
    clip_shape,
    orientation,
    // Matches gauge_ui::MAX_WIDGETS_PER_VIEW. Changing it requires matching firmware work.
    max_widgets_per_view: 8,
    supported_widget_kinds: ALL_WIDGET_KINDS
});

export const DISPLAY_PROFILES: Readonly<Record<DisplayProfileId, DisplayProfile>> = {
    [DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601]: make_profile(
        DISPLAY_PROFILE_IDS.WAVESHARE_143_SH8601,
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
        "Waveshare ESP32-S3 Touch AMOLED 1.43",
        "CO5300",
        "co5300",
        466,
        466,
        "circle",
        "square"
    ),
    [DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V1]: make_profile(
        DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V1,
        "Waveshare ESP32-S3 Touch AMOLED 1.64",
        "V1",
        "co5300",
        280,
        456,
        "rounded_rectangle",
        "portrait"
    ),
    [DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V2]: make_profile(
        DISPLAY_PROFILE_IDS.WAVESHARE_164_CO5300_V2,
        "Waveshare ESP32-S3 Touch AMOLED 1.64",
        "V2",
        "co5300",
        280,
        456,
        "rounded_rectangle",
        "portrait"
    )
};

export const get_display_profile = (id: string): DisplayProfile | undefined => {
    return DISPLAY_PROFILES[id as DisplayProfileId];
};
