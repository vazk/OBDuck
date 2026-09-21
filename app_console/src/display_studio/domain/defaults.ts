import {
    DISPLAY_DOCUMENT_FORMAT,
    type DisplayDocument,
    type GaugeKind,
    type GaugeStyle
} from "./model";
import { DISPLAY_PROFILE_IDS, get_display_profile, type DisplayProfileId } from "./profiles";

const STYLE_COLORS = {
    background_rgb: 0x000000,
    foreground_rgb: 0xf0eee8,
    accent_rgb: 0xe8a52b,
    muted_rgb: 0x70736f,
    warning_rgb: 0xef5b3f
} as const;

const make_style = (id: string, name: string, kind: GaugeKind): GaugeStyle => ({
    id,
    name,
    kind,
    colors: { ...STYLE_COLORS }
});

export const BUILT_IN_GAUGE_STYLES: readonly GaugeStyle[] = [
    make_style("technical-dial", "Technical dial", "dial"),
    make_style("technical-number", "Technical number", "number"),
    make_style("technical-bar", "Technical bar", "bar"),
    make_style("technical-lamp", "Technical lamp", "lamp")
];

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
