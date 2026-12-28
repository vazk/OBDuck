// A widget's scene: everything the painter needs to draw it, in the firmware's terms
// (`gauge_render/src/scene.hpp`): the layout half (kind, bounds, variant, flags, style tables,
// palette, each channel's label, scale, thresholds, target and origin) and the plan half (the
// widget's and each channel's state, value, peak, warning and scale end, and the records a strip,
// gforce or xy draws).
//
// `scene_of()` builds one from the designer's preview state. The preview has a value per channel
// but no history, so it makes the records a Gauge would hold by then: a strip's 60 samples that end
// on the value, a gforce trail that runs to it and an envelope that holds it, and an xy trace up to
// the current x. A record is not a reading, so `no_data` keeps the envelope and the reference run
// and drops the trail and the trace (docs/18 "States"); a strip keeps its samples and gaps the rest.

import { DISPLAY_UNIT_TEXT } from "../domain/gauge_enums";
import type { GaugeInstance, GaugeStyle, ReferencePoint, WidgetFlags } from "../domain/model";
import type { ChannelPreview, PreviewMode, WidgetPreview } from "../designer/preview_state";
import { clamp01, scene_palette, tables_of, value_scale_of, type ScenePalette } from "./geometry";
import type { KindName, Role, StyleTables } from "./gauge_styles_generated";

export type Beyond = "inside" | "above" | "below";

export interface ChannelSpec {
    label: string;
    /** The compiled unit text, `""` for none. */
    unit_text: string;
    minimum: number;
    maximum: number;
    decimals: number;
    warn_lo: number | null;
    warn_hi: number | null;
    target: number | null;
    origin: number | null;
}

export interface ChannelLive {
    state: PreviewMode;
    /** In the display unit; null unless the state is `value`. */
    value: number | null;
    /** The peak hold; null when there is none to show. */
    peak: number | null;
    warning: boolean;
    beyond: Beyond;
}

export interface WidgetScene {
    kind: KindName;
    x: number;
    y: number;
    w: number;
    h: number;
    variant: number;
    flags: WidgetFlags;
    tables: StyleTables;
    palette: ScenePalette;
    spec: readonly ChannelSpec[];
    live: readonly ChannelLive[];
    /** The widget's own state: its most severe channel's. */
    state: PreviewMode;
    /** The warning edge band, lit. It blinks for the first 3 s on a Gauge; the preview shows it lit. */
    band_on: boolean;
    /** strip: the samples, 0 the oldest, null a gap. */
    strip: readonly (number | null)[];
    /** gforce: the trail, 0 the oldest, the newest the current reading. */
    trail: readonly ReferencePoint[];
    /** gforce: the peak envelope, g per direction clockwise from straight ahead; null for none. */
    envelope: readonly number[] | null;
    /** xy: the live trace's bins, null where empty; null when there is no trace. */
    trace: readonly (number | null)[] | null;
    reference: readonly ReferencePoint[];
}

/** gauge_ui's record sizes (`records.hpp`). */
export const STRIP_SAMPLES = 60;
export const GFORCE_TRAIL_DEFAULT = 8;
export const GFORCE_DIRECTIONS = 12;
export const XY_BINS = 51;

const role_hex = (rgb: number): string => `#${rgb.toString(16).toUpperCase().padStart(6, "0")}`;

/** A style record's colours as the painter's palette, with the blends its style lists. */
export const palette_of_record = (tables: StyleTables, style: GaugeStyle): ScenePalette => {
    const roles: Record<Role, string> = {
        background: role_hex(style.colors.background_rgb),
        foreground: role_hex(style.colors.foreground_rgb),
        accent: role_hex(style.colors.accent_rgb),
        muted: role_hex(style.colors.muted_rgb),
        warning: role_hex(style.colors.warning_rgb),
        track: role_hex(style.colors.track_rgb),
        accent2: role_hex(style.colors.accent2_rgb)
    };
    return scene_palette(tables, roles, style.font_id, style.light_face, value_scale_of(style.font_id));
};

const spec_of = (widget: GaugeInstance, index: number): ChannelSpec => {
    const channel = widget.channels[index]!;
    return {
        label: channel.label,
        unit_text: channel.unit === null ? "" : DISPLAY_UNIT_TEXT[channel.unit],
        minimum: channel.scale.minimum,
        maximum: channel.scale.maximum,
        decimals: Math.max(0, Math.min(3, channel.scale.decimals)),
        warn_lo: channel.warn_lo,
        warn_hi: channel.warn_hi,
        target: channel.target,
        origin: channel.origin
    };
};

/** The preview's peak hold: a little above mid-scale, or the value when it is higher. */
export const preview_peak = (spec: ChannelSpec, value: number | null): number => {
    const held = spec.minimum + 0.86 * (spec.maximum - spec.minimum);
    return value === null ? held : Math.max(held, value);
};

const live_of = (kind: KindName, spec: ChannelSpec, channel: ChannelPreview, flags: WidgetFlags): ChannelLive => {
    const holds_peak = flags.show_peak && (kind === "dial" || kind === "number") && (channel.state === "value" || channel.state === "no_data");
    return {
        state: channel.state,
        value: channel.state === "value" ? channel.value : null,
        peak: holds_peak ? preview_peak(spec, channel.state === "value" ? channel.value : null) : null,
        warning: channel.warning,
        beyond: channel.over_range === "maximum" ? "above" : channel.over_range === "minimum" ? "below" : "inside"
    };
};

// --- the records the preview makes ------------------------------------------------------------

/** gen.py's boost series, as fractions of the scale: a rise, a hold, a dip at a gear change, and
 * the run to the end. `end` and `peak` are fractions too; the last sample is `end`. */
export const strip_series = (count: number, end: number, peak: number): number[] => {
    const out: number[] = [];
    const low = 0.133;
    const dip = 0.4;
    const settle = peak - 0.08;
    for (let i = 0; i < count; i++) {
        const t = count > 1 ? i / (count - 1) : 1;
        let v: number;
        if (t < 0.2) {
            v = low + 0.017 * Math.sin(i * 1.3);
        } else if (t < 0.42) {
            v = low + (peak - low) * (1 - (1 - (t - 0.2) / 0.22) ** 2.2);
        } else if (t < 0.6) {
            v = peak - 0.08 * (t - 0.42) / 0.18 + 0.01 * Math.sin(i * 1.7);
        } else if (t < 0.66) {
            v = settle - dip * Math.sin((t - 0.6) / 0.06 * Math.PI);
        } else {
            v = settle + (end - settle) * (t - 0.66) / 0.34 + 0.013 * Math.sin((t - 0.66) * 18) * (1 - t) * 3;
        }
        out.push(v);
    }
    if (out.length > 0) {
        out[out.length - 1] = end;
    }
    return out;
};

const strip_of = (spec: ChannelSpec, live: ChannelLive): (number | null)[] => {
    if (live.state !== "value" && live.state !== "no_data") {
        return [];
    }
    const span = spec.maximum - spec.minimum;
    const at = (f: number): number => spec.minimum + f * span;
    const end = live.value === null ? 0.81 : (live.value - spec.minimum) / (span || 1);
    const peak = Math.max(0.89, Math.min(1, end + 0.05));
    const samples: (number | null)[] = strip_series(STRIP_SAMPLES, end, Math.max(peak, end)).map(at);
    if (live.state === "no_data") {
        // The samples stop at 80 % of the window: the gap is on the right.
        for (let i = Math.round(STRIP_SAMPLES * 0.8); i < STRIP_SAMPLES; i++) {
            samples[i] = null;
        }
    }
    return samples;
};

/** gauge_ui's GforceHistory direction: clockwise from +y (straight ahead) towards +x. */
export const gforce_direction = (x: number, y: number): number => {
    if (x === 0 && y === 0) {
        return 0;
    }
    let degrees = Math.atan2(x, y) * 180 / Math.PI;
    if (degrees < 0) {
        degrees += 360;
    }
    return Math.floor((degrees + 360 / GFORCE_DIRECTIONS / 2) / (360 / GFORCE_DIRECTIONS)) % GFORCE_DIRECTIONS;
};

/** gen.py's envelope shape, g per direction: the record a drive leaves behind. */
export const SAMPLE_ENVELOPE: readonly number[] = [0.65, 0.8, 1.1, 1.25, 1.3, 1.2, 1.15, 1.2, 1.3, 1.25, 1.05, 0.8];

/** An envelope that has seen `readings` too: each direction holds its largest magnitude. */
export const envelope_with = (base: readonly number[], readings: readonly ReferencePoint[]): number[] => {
    const out = [...base];
    for (const point of readings) {
        const direction = gforce_direction(point.x, point.y);
        out[direction] = Math.max(out[direction] ?? 0, Math.hypot(point.x, point.y));
    }
    return out;
};

/** A trail of `count` readings that curves in from near the centre to `(x, y)`, the newest last. */
export const gforce_trail = (x: number, y: number, count: number): ReferencePoint[] => {
    const out: ReferencePoint[] = [];
    for (let i = 0; i < count; i++) {
        const t = count > 1 ? i / (count - 1) : 1;
        const ease = 1 - (1 - t) ** 2;
        // A slight bow, so the trail reads as a path and not a radius.
        const bow = Math.sin(t * Math.PI) * 0.12;
        out.push({ x: x * ease - y * bow, y: y * ease + x * bow });
    }
    if (out.length > 0) {
        out[out.length - 1] = { x, y };
    }
    return out;
};

/** The bin centres of an xy trace, as gauge_ui's `XyTrace::bin_x`. */
export const xy_bin_x = (minimum: number, maximum: number, bin: number): number =>
    minimum + (maximum - minimum) * bin / (XY_BINS - 1);

/** The live trace up to `x`: each bin at or below it holds a y that rises to `y` along a pull's
 * S-curve, from the reference run's shape when there is one. */
const xy_trace_of = (x_spec: ChannelSpec, y_spec: ChannelSpec, x: number, y: number, reference: readonly ReferencePoint[]): (number | null)[] => {
    const bins: (number | null)[] = [];
    const x_span = x_spec.maximum - x_spec.minimum || 1;
    const t_now = clamp01((x - x_spec.minimum) / x_span);
    const curve = (t: number): number => 1 / (1 + Math.exp(-(t - 0.3) * 9));
    const reference_at = (bx: number): number | null => {
        if (reference.length < 2) {
            return null;
        }
        for (let i = 1; i < reference.length; i++) {
            const a = reference[i - 1]!;
            const b = reference[i]!;
            if (bx <= b.x) {
                const f = b.x === a.x ? 0 : (bx - a.x) / (b.x - a.x);
                return a.y + (b.y - a.y) * clamp01(f);
            }
        }
        return reference[reference.length - 1]!.y;
    };
    const ref_now = reference_at(x);
    for (let bin = 0; bin < XY_BINS; bin++) {
        const bx = xy_bin_x(x_spec.minimum, x_spec.maximum, bin);
        if (bx > x) {
            bins.push(null);
            continue;
        }
        const from_reference = reference_at(bx);
        if (from_reference !== null && ref_now !== null) {
            // The reference run's shape, moved to meet the current point.
            bins.push(from_reference + (y - ref_now));
        } else {
            const t = clamp01((bx - x_spec.minimum) / x_span);
            const base = y_spec.minimum + (y_spec.maximum - y_spec.minimum) * 0.12;
            bins.push(base + (y - base) * curve(t) / (curve(t_now) || 1));
        }
    }
    return bins;
};

// --- the scene -------------------------------------------------------------------------------

/** The tables a style record draws with: its own, or the first style's for one this Console does
 * not know (it cannot be compiled either, and the designer says so). */
export const tables_for_record = (style: GaugeStyle | undefined): StyleTables =>
    tables_of(style?.gauge_style ?? "rounded_ring") ?? tables_of("rounded_ring")!;

/** A record for a widget that names none: the first style's first palette. */
const fallback_palette = (tables: StyleTables): ScenePalette => {
    const palette = tables.palettes[0]!;
    return scene_palette(
        tables,
        Object.fromEntries(Object.entries(palette.roles).map(([role, color]) => [role, color.hex])) as Record<Role, string>,
        palette.font_id,
        palette.light_face,
        palette.value_scale
    );
};

/** A widget's scene from the designer's preview of it. */
export const scene_of = (widget: GaugeInstance, preview: WidgetPreview, style: GaugeStyle | undefined): WidgetScene => {
    const tables = tables_for_record(style);
    const palette = style === undefined ? fallback_palette(tables) : palette_of_record(tables, style);
    const spec = widget.channels.map((_, index) => spec_of(widget, index));
    const live = widget.channels.map((_, index) => {
        const channel = preview.channels[index] ?? { state: preview.state, value: null, warning: false, over_range: null, text: "" };
        return live_of(widget.kind, spec[index]!, channel, widget.flags);
    });
    const scene: WidgetScene = {
        kind: widget.kind,
        x: widget.bounds.x,
        y: widget.bounds.y,
        w: widget.bounds.width,
        h: widget.bounds.height,
        variant: widget.variant,
        flags: widget.flags,
        tables,
        palette,
        spec,
        live,
        state: preview.state,
        band_on: true,
        strip: [],
        trail: [],
        envelope: null,
        trace: null,
        reference: widget.reference_run
    };
    const records_kept = preview.state === "value" || preview.state === "no_data";
    if (widget.kind === "strip" && spec[0] !== undefined && live[0] !== undefined) {
        scene.strip = strip_of(spec[0], live[0]);
    }
    if (widget.kind === "gforce" && records_kept) {
        const x = live[0]?.value ?? null;
        const y = live[1]?.value ?? null;
        const trail = preview.state === "value" && x !== null && y !== null
            ? gforce_trail(x, y, widget.param > 0 ? Math.min(widget.param, GFORCE_TRAIL_DEFAULT) : GFORCE_TRAIL_DEFAULT)
            : [];
        scene.trail = trail;
        scene.envelope = envelope_with(SAMPLE_ENVELOPE, trail);
    }
    if (widget.kind === "xy" && preview.state === "value" && spec[0] !== undefined && spec[1] !== undefined) {
        const x = live[0]?.value ?? null;
        const y = live[1]?.value ?? null;
        if (x !== null && y !== null) {
            scene.trace = xy_trace_of(spec[0], spec[1], x, y, widget.reference_run);
        }
    }
    return scene;
};
