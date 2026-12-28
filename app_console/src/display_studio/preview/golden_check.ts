// The preview against a style's golden images, by the firmware harness's rule
// (`gauge_render/test/golden_harness.cpp`): the pure half of `scripts/check_preview_golden.cjs`.
//
// The cases are `tools/gauge_render_cases.py`'s, the file the firmware harness reads: per golden
// image, the widget, its channels and, per channel, the state, value, peak, warning and scale end,
// with the strip samples, the gforce trail and envelope, and the xy bins and reference run.
// `scene_from_case()` turns one into the painter's scene, offering the records as the firmware's
// histories would (the envelope is a record, so the trail's readings grow it), and the script
// renders the painted SVG in Electron and compares it here.
//
// THE RULE, as the firmware harness's. A colour class is one RGB565 value the palette lists: each
// role but the background, and each blend the style lists. A pixel belongs to a class when its
// RGB565 is exactly that value; anti-aliased and glyph edges belong to none and are not compared.
// Per class, `missing` counts golden pixels with no rendered pixel of the class within 2 px, and
// `extra` the reverse; each may be at most max(80, 3 % of its pixels). A colour the golden image
// uses in 80 pixels or more must also appear in the render. Pixels outside the panel circle
// (#202020 in the golden image) are not compared.

import { UNIT_TEXTS, type BlendName, type KindName, type Role, type StyleTables } from "./gauge_styles_generated";
import { palette_of_tables, rgb565_of, type ScenePalette } from "./geometry";
import { envelope_with, GFORCE_DIRECTIONS, GFORCE_TRAIL_DEFAULT, type Beyond, type ChannelLive, type ChannelSpec, type WidgetScene } from "./scene";
import type { PreviewMode } from "../designer/preview_state";
import type { ReferencePoint } from "../domain/model";

export const DILATION_PX = 2;
export const ABS_TOLERANCE = 80;
export const FRACTION_TOLERANCE = 0.03;

const FLAG_BITS = { show_value: 1, show_label: 2, show_peak: 4, show_level_bar: 8 } as const;

export interface GoldenCase {
    name: string;
    kind: KindName;
    bounds: [number, number, number, number];
    palette: number;
    variant: number;
    flags: number;
    overlay: string;
    channels: { spec: ChannelSpec; live: ChannelLive }[];
    widget_state: PreviewMode;
    strip: (number | null)[];
    trail: number[];
    envelope: number[];
    trace: (number | null)[];
    reference: number[];
}

const state_named = (name: string | undefined): PreviewMode =>
    name === "VALUE" ? "value" : name === "NO_DATA" ? "no_data" : name === "UNAVAILABLE" ? "unavailable" : "blocked";

const number_of = (text: string | undefined): number | null => {
    if (text === undefined || text === "nan") {
        return null;
    }
    const value = Number(text);
    return Number.isFinite(value) ? value : null;
};

const unit_text_of = (unit: number): string => UNIT_TEXTS.find((entry) => entry.display_unit === unit)?.text ?? "";

/** `tools/gauge_render_cases.py`'s output, one case per golden image. */
export const parse_cases = (text: string): GoldenCase[] => {
    const cases: GoldenCase[] = [];
    let current: GoldenCase | null = null;
    for (const raw of text.split("\n")) {
        const words = raw.trim().split(/\s+/u).filter((word) => word !== "");
        const key = words[0];
        if (key === undefined) {
            continue;
        }
        if (key === "case") {
            current = {
                name: words[1] ?? "", kind: "dial", bounds: [0, 0, 466, 466], palette: 0, variant: 0, flags: 0, overlay: "",
                channels: [], widget_state: "blocked", strip: [], trail: [], envelope: [], trace: [], reference: []
            };
            continue;
        }
        if (current === null) {
            continue;
        }
        const values = words.slice(1);
        switch (key) {
            case "kind":
                current.kind = (values[0] ?? "DIAL").toLowerCase() as KindName;
                break;
            case "bounds":
                current.bounds = [0, 1, 2, 3].map((i) => Number(values[i])) as [number, number, number, number];
                break;
            case "palette":
                current.palette = Number(values[0]);
                break;
            case "variant":
                current.variant = Number(values[0]);
                break;
            case "flags":
                current.flags = Number(values[0]);
                break;
            case "overlay":
                current.overlay = values[0] ?? "";
                break;
            case "channel": {
                const fields = new Map(values.slice(1).map((pair) => {
                    const at = pair.indexOf("=");
                    return [pair.slice(0, at), pair.slice(at + 1)] as const;
                }));
                current.channels.push({
                    spec: {
                        label: (fields.get("label") ?? "").replace(/_/gu, " "),
                        unit_text: unit_text_of(Number(fields.get("unit") ?? 0)),
                        minimum: number_of(fields.get("min")) ?? 0,
                        maximum: number_of(fields.get("max")) ?? 1,
                        decimals: Number(fields.get("decimals") ?? 0),
                        warn_lo: number_of(fields.get("warn_lo")),
                        warn_hi: number_of(fields.get("warn_hi")),
                        target: number_of(fields.get("target")),
                        origin: number_of(fields.get("origin"))
                    },
                    live: { state: "blocked", value: null, peak: null, warning: false, beyond: "inside" }
                });
                break;
            }
            case "live": {
                const channel = current.channels[Number(values[0])];
                if (channel !== undefined) {
                    const beyond: Beyond = values[5] === "2" ? "above" : values[5] === "1" ? "below" : "inside";
                    channel.live = { state: state_named(values[1]), value: number_of(values[2]), peak: number_of(values[3]), warning: values[4] === "1", beyond };
                }
                break;
            }
            case "widget_state":
                current.widget_state = state_named(values[0]);
                break;
            case "strip":
                current.strip = values.map(number_of);
                break;
            case "trail":
                current.trail = values.map((value) => number_of(value) ?? 0);
                break;
            case "envelope":
                current.envelope = values.map((value) => number_of(value) ?? 0);
                break;
            case "trace":
                current.trace = values.map(number_of);
                break;
            case "reference":
                current.reference = values.map((value) => number_of(value) ?? 0);
                break;
            case "end":
                cases.push(current);
                current = null;
                break;
            default:
                break;
        }
    }
    return cases;
};

const pairs = (flat: readonly number[]): ReferencePoint[] => {
    const out: ReferencePoint[] = [];
    for (let i = 0; i + 1 < flat.length; i += 2) {
        out.push({ x: flat[i]!, y: flat[i + 1]! });
    }
    return out;
};

/** A case as the painter's scene, its records offered as the firmware's histories would hold them. */
export const scene_from_case = (c: GoldenCase, tables: StyleTables): { scene: WidgetScene; palette: ScenePalette } => {
    const palette = palette_of_tables(tables, tables.palettes[c.palette] ?? tables.palettes[0]!);
    const records = c.widget_state === "value" || c.widget_state === "no_data";
    // A unit text is drawn only for a channel with a reading or none yet, as the plan hands it.
    const channels = c.channels.map(({ spec, live }) => ({
        spec: { ...spec, unit_text: live.state === "value" || live.state === "no_data" ? spec.unit_text : "" },
        live
    }));
    let trail: ReferencePoint[] = [];
    let envelope: number[] | null = null;
    if (c.kind === "gforce" && records) {
        // The envelope is offered direction by direction, then the trail and the current reading:
        // each grows the envelope where it is larger.
        const base = c.envelope.length === GFORCE_DIRECTIONS ? c.envelope : new Array<number>(GFORCE_DIRECTIONS).fill(0);
        const offered = pairs(c.trail);
        const x = channels[0]?.live.value ?? null;
        const y = channels[1]?.live.value ?? null;
        if (c.widget_state === "value" && x !== null && y !== null) {
            offered.push({ x, y });
            trail = offered.slice(-GFORCE_TRAIL_DEFAULT);
        }
        envelope = envelope_with(base, c.widget_state === "value" ? offered : []);
    }
    const scene: WidgetScene = {
        kind: c.kind,
        x: c.bounds[0],
        y: c.bounds[1],
        w: c.bounds[2],
        h: c.bounds[3],
        variant: c.variant,
        flags: {
            show_value: (c.flags & FLAG_BITS.show_value) !== 0,
            show_label: (c.flags & FLAG_BITS.show_label) !== 0,
            show_peak: (c.flags & FLAG_BITS.show_peak) !== 0,
            show_level_bar: (c.flags & FLAG_BITS.show_level_bar) !== 0
        },
        tables,
        palette,
        spec: channels.map((channel) => channel.spec),
        live: channels.map((channel) => channel.live),
        state: c.widget_state,
        band_on: true,
        strip: c.kind === "strip" && records ? c.strip : [],
        trail,
        envelope,
        trace: c.kind === "xy" && c.widget_state === "value" && c.trace.length > 0 ? c.trace : null,
        reference: c.kind === "xy" ? pairs(c.reference) : []
    };
    return { scene, palette };
};

export interface ColorClass {
    name: string;
    rgb565: number;
}

/** The classes a case is compared in: each role but the background, each listed blend, none of
 * them the background's colour; two of one colour are one class. */
export const classes_of = (palette: ScenePalette): ColorClass[] => {
    const background = rgb565_of(palette.roles.background);
    const out: ColorClass[] = [];
    const seen = new Set<number>([background]);
    const add = (name: string, hex: string): void => {
        const rgb565 = rgb565_of(hex);
        if (!seen.has(rgb565)) {
            seen.add(rgb565);
            out.push({ name, rgb565 });
        }
    };
    (["foreground", "accent", "muted", "warning", "track", "accent2"] as Role[]).forEach((role) => add(role, palette.roles[role]));
    (Object.entries(palette.blends) as [BlendName, string][]).sort(([a], [b]) => a.localeCompare(b)).forEach(([name, hex]) => add(name, hex));
    return out;
};

/** An image as the comparison reads it: RGB565 per pixel, and which pixels lie outside the panel. */
export interface Image565 {
    width: number;
    height: number;
    px: Uint16Array;
    outside: Uint8Array;
}

export const to565 = (r: number, g: number, b: number): number => ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);

/** A BGRA or RGBA bitmap as RGB565; a pixel of exactly #202020 is outside the panel. */
export const image_from_bitmap = (bitmap: Uint8Array, width: number, height: number, order: "bgra" | "rgba"): Image565 => {
    const px = new Uint16Array(width * height);
    const outside = new Uint8Array(width * height);
    for (let i = 0; i < width * height; i++) {
        const r = bitmap[4 * i + (order === "bgra" ? 2 : 0)]!;
        const g = bitmap[4 * i + 1]!;
        const b = bitmap[4 * i + (order === "bgra" ? 0 : 2)]!;
        px[i] = to565(r, g, b);
        outside[i] = r === 0x20 && g === 0x20 && b === 0x20 ? 1 : 0;
    }
    return { width, height, px, outside };
};

/** Within `radius` px of a set pixel of `mask`, in a square neighbourhood. */
export const dilate = (mask: Uint8Array, width: number, height: number, radius = DILATION_PX): Uint8Array => {
    const rows = new Uint8Array(mask.length);
    const out = new Uint8Array(mask.length);
    for (let y = 0; y < height; y++) {
        for (let x = 0; x < width; x++) {
            let v = 0;
            for (let d = -radius; d <= radius && v === 0; d++) {
                const xx = x + d;
                v = xx >= 0 && xx < width ? mask[y * width + xx]! : 0;
            }
            rows[y * width + x] = v;
        }
    }
    for (let y = 0; y < height; y++) {
        for (let x = 0; x < width; x++) {
            let v = 0;
            for (let d = -radius; d <= radius && v === 0; d++) {
                const yy = y + d;
                v = yy >= 0 && yy < height ? rows[yy * width + x]! : 0;
            }
            out[y * width + x] = v;
        }
    }
    return out;
};

export interface ClassResult {
    name: string;
    rgb565: number;
    golden: number;
    rendered: number;
    missing: number;
    extra: number;
    pass: boolean;
}

export interface Comparison {
    pass: boolean;
    classes: ClassResult[];
    /** Per pixel: 1 missing, 2 extra, 3 both. */
    map: Uint8Array;
}

const tolerance = (count: number): number => Math.max(ABS_TOLERANCE, Math.floor(FRACTION_TOLERANCE * count));

/** The comparison of one case: `golden` and `rendered` of one size, the circle's centre at the middle. */
export const compare_images = (golden: Image565, rendered: Image565, classes: readonly ColorClass[]): Comparison => {
    const { width, height } = golden;
    const size = width * height;
    const inside = new Uint8Array(size);
    const r_in = Math.min(width, height) / 2 - 1;
    for (let y = 0; y < height; y++) {
        for (let x = 0; x < width; x++) {
            const dx = x + 0.5 - width / 2;
            const dy = y + 0.5 - height / 2;
            inside[y * width + x] = golden.outside[y * width + x] === 0 && dx * dx + dy * dy < r_in * r_in ? 1 : 0;
        }
    }
    const map = new Uint8Array(size);
    const results: ClassResult[] = [];
    let pass = true;
    for (const entry of classes) {
        const g = new Uint8Array(size);
        const r = new Uint8Array(size);
        let golden_count = 0;
        let rendered_count = 0;
        for (let i = 0; i < size; i++) {
            g[i] = inside[i] === 1 && golden.px[i] === entry.rgb565 ? 1 : 0;
            r[i] = inside[i] === 1 && rendered.px[i] === entry.rgb565 ? 1 : 0;
            golden_count += g[i]!;
            rendered_count += r[i]!;
        }
        const gd = dilate(g, width, height);
        const rd = dilate(r, width, height);
        let missing = 0;
        let extra = 0;
        for (let i = 0; i < size; i++) {
            if (g[i] === 1 && rd[i] === 0) {
                missing++;
                map[i]! |= 1;
            }
            if (r[i] === 1 && gd[i] === 0) {
                extra++;
                map[i]! |= 2;
            }
        }
        const colour_used = golden_count < ABS_TOLERANCE || rendered_count > 0;
        const ok = missing <= tolerance(golden_count) && extra <= tolerance(rendered_count) && colour_used;
        pass = pass && ok;
        results.push({ name: entry.name, rgb565: entry.rgb565, golden: golden_count, rendered: rendered_count, missing, extra, pass: ok });
    }
    return { pass, classes: results, map };
};
