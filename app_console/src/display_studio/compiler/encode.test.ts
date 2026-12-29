import { describe, expect, it } from "vitest";

import { create_display_document, single_channel_widget } from "../domain/defaults";
import { GAUGE_KINDS, WIRE_DISPLAY_UNIT, WIRE_GAUGE_STYLE, WIRE_VALUE_FONT, type DisplayUnitId } from "../domain/gauge_enums";
import type { DisplayDocument, GaugeChannel, GaugeInstance, GaugeKind, GaugeStyle, SignalCatalogEntry } from "../domain/model";
import { DISPLAY_PROFILES, DISPLAY_PROFILE_IDS } from "../domain/profiles";
import { DisplayBundleV2 } from "../../protocol/generated/display";
import { FORMAT_2_LIMITS, FORMAT_2_RULES, validate_bundle_model } from "./bundle_rules";
import type { BundleTarget } from "./encode";
import { compile_display_bundle, encode_display_bundle } from "./encode";

const SIGNALS: readonly SignalCatalogEntry[] = [
    { name: "coolant_c", unit: "degC", type: "f32" },
    { name: "engine_rpm", unit: "rpm", type: "f32" },
    { name: "mil_on", unit: "bool", type: "bool" }
];

const TARGET: BundleTarget = {
    device_id: Uint8Array.from({ length: 16 }, (_, index) => 0xc0 + index),
    hardware: "waveshare-amoled-143",
    dictionary_sha256: new Uint8Array(32).fill(0xd7)
};

/** The same xorshift the protocol fuzz uses, so a failure reproduces from its seed. */
class Random {
    private state: number;

    constructor(seed: number) {
        this.state = seed >>> 0;
    }

    next(): number {
        let value = this.state;
        value ^= value << 13;
        value >>>= 0;
        value ^= value >>> 17;
        value ^= value << 5;
        value >>>= 0;
        this.state = value;
        return value;
    }

    below(bound: number): number {
        return this.next() % bound;
    }

    float(minimum: number, maximum: number): number {
        return minimum + (this.next() / 0x100000000) * (maximum - minimum);
    }

    pick<T>(items: readonly T[]): T {
        return items[this.below(items.length)]!;
    }
}

const PRINTABLE = " !#$%&*+-/0123456789=ABCDEFGHIJKLMNOPQRSTUVWXYZ_abcdefghijklmnopqrstuvwxyz~";
const STYLE_IDS = Object.keys(WIRE_GAUGE_STYLE) as GaugeStyle["gauge_style"][];
const FONT_IDS = Object.keys(WIRE_VALUE_FONT) as GaugeStyle["font_id"][];
const UNIT_IDS = Object.keys(WIRE_DISPLAY_UNIT) as DisplayUnitId[];

const random_text = (random: Random, length: number): string =>
    Array.from({ length }, () => PRINTABLE[random.below(PRINTABLE.length)]).join("");

const CHANNELS_BY_KIND: Readonly<Record<GaugeKind, [number, number]>> = {
    dial: [1, 1], number: [1, 1], bar: [1, 1], strip: [1, 1], lamp: [1, 1],
    dual: [2, 2], gforce: [2, 2], xy: [2, 2], columns: [2, 8]
};

/** A scale whose widest value formats in 5 characters at its decimals: 9000 at 0 decimals, 90.0
 * at 1, 9.00 at 2, and at 3 nothing negative, since "-0.001" is already 6. */
const random_scale = (random: Random): GaugeChannel["scale"] => {
    const decimals = random.below(FORMAT_2_RULES.max_decimals + 1);
    const limit = [9000, 90, 9, 9][decimals]!;
    const floor = decimals === 3 ? 0 : -limit;
    const minimum = random.below(4) === 0 ? 0 : random.float(floor, limit / 2);
    const maximum = minimum + random.float(0.5, limit - minimum);
    return { minimum, maximum, decimals, dirty_epsilon: random.below(3) === 0 ? 0 : random.float(0, 1) };
};

const within = (random: Random, scale: GaugeChannel["scale"]): number => random.float(scale.minimum, scale.maximum);

/** A random channel a `kind` widget takes at `index`, sharing `first`'s conversion and scale on
 * `columns`. */
const random_channel = (random: Random, kind: GaugeKind, index: number, first: GaugeChannel | undefined): GaugeChannel => {
    const label = random_text(random, random.below(FORMAT_2_LIMITS.label_bytes + 1));
    if (kind === "lamp") {
        return { label, signal_name: "mil_on", source_unit: "bool", unit: null, gain: 1, offset: 0,
            scale: { minimum: 0, maximum: 1, decimals: 0, dirty_epsilon: 0 }, warn_lo: null, warn_hi: null, target: null, origin: null };
    }
    const signal = random.pick(SIGNALS.slice(0, 2));
    if (kind === "columns" && first !== undefined) {
        return { ...first, label, warn_lo: null, warn_hi: null };
    }
    const scale = random_scale(random);
    const thresholds = kind !== "gforce" && (kind !== "columns" || index === 0) && random.below(2) === 0;
    const [low, high] = [within(random, scale), within(random, scale)].sort((left, right) => left - right) as [number, number];
    const targets = (kind === "dial" || kind === "bar" || kind === "dual") && random.below(2) === 0;
    return {
        label,
        signal_name: signal.name,
        source_unit: signal.unit,
        unit: random.pick(UNIT_IDS),
        gain: random.pick([1, 1.8, 0.01, 0.621371, -2]),
        offset: random.pick([0, 32, -1.013]),
        scale,
        warn_lo: thresholds && low < high ? low : null,
        warn_hi: thresholds ? high : null,
        target: targets ? within(random, scale) : null,
        origin: targets ? within(random, scale) : null
    };
};

/** A random document the validator accepts, up to every bound, in a random 1.43 profile. */
const random_document = (random: Random, seed: number): DisplayDocument => {
    const profiles = Object.values(DISPLAY_PROFILES);
    const profile = random.pick(profiles);
    const base = create_display_document({ id: `doc-${String(seed)}`, name: "Random", display_profile_id: profile.id });
    const styles: GaugeStyle[] = Array.from({ length: 1 + random.below(FORMAT_2_LIMITS.styles) }, (_, index) => ({
        id: `style-${String(index)}`,
        name: `Style ${String(index)}`,
        gauge_style: random.pick(STYLE_IDS),
        palette_id: "random",
        font_id: random.pick(FONT_IDS),
        colors: {
            background_rgb: random.below(0x1000000),
            foreground_rgb: random.below(0x1000000),
            accent_rgb: random.below(0x1000000),
            muted_rgb: random.below(0x1000000),
            warning_rgb: random.below(0x1000000),
            track_rgb: random.below(0x1000000),
            accent2_rgb: random.below(0x1000000)
        },
        light_face: random.below(2) === 0
    }));
    const views = Array.from({ length: 1 + random.below(FORMAT_2_LIMITS.views) }, (_, view_index) => {
        let channel_budget = FORMAT_2_LIMITS.channels_per_view;
        let point_budget = FORMAT_2_LIMITS.reference_points_per_view;
        const widgets: GaugeInstance[] = [];
        const wanted = random.below(FORMAT_2_LIMITS.widgets_per_view + 1);
        for (let widget_index = 0; widget_index < wanted; widget_index++) {
            const kind = random.pick(GAUGE_KINDS);
            const [fewest, most] = CHANNELS_BY_KIND[kind];
            if (channel_budget < fewest) {
                break;
            }
            const count = fewest + random.below(Math.min(most, channel_budget) - fewest + 1);
            channel_budget -= count;
            const channels: GaugeChannel[] = [];
            for (let index = 0; index < count; index++) {
                channels.push(random_channel(random, kind, index, channels[0]));
            }
            const width = 1 + random.below(profile.width_px);
            const height = 1 + random.below(profile.height_px);
            let reference_run: { x: number; y: number }[] = [];
            if (kind === "xy" && random.below(2) === 0) {
                const points = Math.min(random.below(FORMAT_2_RULES.reference_points_per_widget + 1), point_budget);
                point_budget -= points;
                const [x_axis, y_axis] = channels as [GaugeChannel, GaugeChannel];
                reference_run = Array.from({ length: points }, () => ({ x: within(random, x_axis.scale), y: within(random, y_axis.scale) }))
                    .sort((left, right) => left.x - right.x);
            }
            widgets.push({
                id: `w-${String(view_index)}-${String(widget_index)}`,
                kind,
                style_id: random.pick(styles).id,
                bounds: {
                    x: random.below(profile.width_px - width + 1),
                    y: random.below(profile.height_px - height + 1),
                    width,
                    height
                },
                variant: kind === "dial" || kind === "bar" ? random.below(2) : 0,
                flags: { show_value: random.below(2) === 0, show_label: random.below(2) === 0, show_peak: random.below(2) === 0,
                    show_level_bar: random.below(2) === 0 },
                param: kind === "strip" ? random.pick([0, 10, 30, 300]) : kind === "gforce" ? random.pick([0, 4, 8, 16]) : 0,
                channels,
                reference_run
            });
        }
        return {
            id: `view-${String(view_index)}`,
            name: random_text(random, 1 + random.below(FORMAT_2_LIMITS.view_name_bytes)).replace(/^ /u, "V"),
            widgets
        };
    });
    return { ...base, styles, views, default_view_id: random.pick(views).id, follow_group: random.below(2) === 0 };
};

describe("encode_display_bundle under seeded random documents", () => {
    it("compiles, stays within the largest encoding, decodes back and encodes identically twice", () => {
        const random = new Random(0x0d15b0de);
        let largest = 0;
        for (let seed = 0; seed < 400; seed += 1) {
            const document = random_document(random, seed);
            const compiled = compile_display_bundle(document, { signals: SIGNALS, target: TARGET });
            if (!compiled.ok) {
                throw new Error(`seed ${String(seed)}: ${JSON.stringify([compiled.issues.filter((issue) => issue.severity === "error"), compiled.bundle_issues])}`);
            }
            largest = Math.max(largest, compiled.bytes.length);
            expect(compiled.bytes.length).toBeLessThanOrEqual(31302);
            const again = compile_display_bundle(document, { signals: SIGNALS, target: TARGET });
            expect(again.ok && Buffer.from(again.bytes).equals(Buffer.from(compiled.bytes))).toBe(true);

            // What a Gauge would decode is what was compiled, every float as binary32.
            const decoded = DisplayBundleV2.decode(compiled.bytes);
            expect(decoded.views.length).toBe(compiled.model.views.length);
            decoded.views.forEach((view, view_index) => {
                const source = compiled.model.views[view_index]!;
                expect(view.widgets.map((widget) => widget.style_index)).toStrictEqual(source.widgets.map((widget) => widget.style_index));
                expect(view.widgets.map((widget) => widget.flags)).toStrictEqual(source.widgets.map((widget) => widget.flags));
                view.channels.forEach((channel, channel_index) => {
                    const expected = source.channels[channel_index]!;
                    expect(channel.minimum).toBe(Math.fround(expected.minimum));
                    expect(channel.maximum).toBe(Math.fround(expected.maximum));
                    expect(channel.warn_hi ?? null).toBe(expected.warn_hi === null ? null : Math.fround(expected.warn_hi));
                    expect(channel.signal_name).toBe(expected.signal_name);
                });
                expect(view.reference_points.length).toBe(source.reference_points.length);
            });
            expect(validate_bundle_model(compiled.model, {
                device: TARGET,
                install: { display_profile: compiled.model.display_profile, dictionary_sha256: TARGET.dictionary_sha256, signals: SIGNALS }
            })).toStrictEqual([]);
        }
        expect(largest).toBeGreaterThan(2000);
    });
});

describe("compile_display_bundle", () => {
    const document = (): DisplayDocument => {
        const base = create_display_document({ id: "one", name: "One", display_profile_id: DISPLAY_PROFILE_IDS.WAVESHARE_143_CO5300 });
        return {
            ...base,
            views: [{
                ...base.views[0]!,
                widgets: [single_channel_widget({
                    id: "rpm",
                    kind: "number",
                    label: "RPM",
                    signal_name: "engine_rpm",
                    source_unit: "rpm",
                    scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
                    bounds: { x: 83, y: 183, width: 300, height: 100 }
                })]
            }]
        };
    };

    const with_channel = (source: DisplayDocument, change: Partial<GaugeChannel>): DisplayDocument => {
        const widget = source.views[0]!.widgets[0]!;
        return {
            ...source,
            views: [{ ...source.views[0]!, widgets: [{ ...widget, channels: [{ ...widget.channels[0]!, ...change }] }] }]
        };
    };

    it("writes -0 as +0, so a document's -0 and +0 are the same bundle", () => {
        const plus = compile_display_bundle(document(), { signals: SIGNALS, target: TARGET });
        const scale = document().views[0]!.widgets[0]!.channels[0]!.scale;
        const minus = compile_display_bundle(with_channel(document(), { scale: { ...scale, minimum: -0 }, offset: -0 }), { signals: SIGNALS, target: TARGET });
        expect(plus.ok && minus.ok).toBe(true);
        if (plus.ok && minus.ok) {
            expect(Buffer.from(minus.bytes).equals(Buffer.from(plus.bytes))).toBe(true);
        }
    });

    it("writes an optional float when it is set, zero included, and not when it is unset", () => {
        const unset = compile_display_bundle(document(), { signals: SIGNALS, target: TARGET });
        const zero = compile_display_bundle(with_channel(document(), { warn_lo: 0 }), { signals: SIGNALS, target: TARGET });
        if (!unset.ok || !zero.ok) {
            throw new Error("both compile");
        }
        expect(DisplayBundleV2.decode(unset.bytes).views[0]?.channels[0]?.warn_lo).toBeUndefined();
        expect(DisplayBundleV2.decode(zero.bytes).views[0]?.channels[0]?.warn_lo).toBe(0);
        expect(zero.bytes.length).toBe(unset.bytes.length + 5);
    });

    it("writes the project's brightness from its compile option, and leaves it unset without one", () => {
        const unset = compile_display_bundle(document(), { signals: SIGNALS, target: TARGET });
        const set = compile_display_bundle(document(), { signals: SIGNALS, target: TARGET, brightness_percent: 40 });
        if (!unset.ok || !set.ok) {
            throw new Error("both compile");
        }
        expect(unset.model.brightness_percent).toBe(0);
        expect(DisplayBundleV2.decode(unset.bytes).brightness_percent).toBe(0);
        expect(set.model.brightness_percent).toBe(40);
        // Field 10, varint 40, after the views: 50 28. Unset, 0, is omitted.
        expect(Buffer.from(set.bytes).equals(Buffer.concat([Buffer.from(unset.bytes), Buffer.from([0x50, 0x28])]))).toBe(true);
        for (const percent of [1, 19, 101]) {
            const refused = compile_display_bundle(document(), { signals: SIGNALS, target: TARGET, brightness_percent: percent });
            expect(refused.ok ? [] : refused.bundle_issues.map((issue) => issue.rule), String(percent)).toStrictEqual(["BRIGHTNESS_INVALID"]);
        }
    });

    it("writes a lamp channel's label, signal and source unit only", () => {
        const lamp = document();
        const widget = single_channel_widget({
            id: "mil",
            kind: "lamp",
            label: "MIL",
            signal_name: "mil_on",
            source_unit: "bool",
            scale: { minimum: 0, maximum: 1, decimals: 0, dirty_epsilon: 1 },
            bounds: { x: 183, y: 183, width: 100, height: 100 }
        });
        const compiled = compile_display_bundle(
            { ...lamp, views: [{ ...lamp.views[0]!, widgets: [{ ...widget, channels: [{ ...widget.channels[0]!, gain: 1, warn_hi: 1 }] }] }] },
            { signals: SIGNALS, target: TARGET }
        );
        if (!compiled.ok) {
            throw new Error(`must compile: ${JSON.stringify(compiled.issues)}`);
        }
        expect(DisplayBundleV2.decode(compiled.bytes).views[0]?.channels[0]).toStrictEqual({
            label: "MIL", signal_name: "mil_on", source_unit: "bool", unit: 0, gain: 0, offset: 0, minimum: 0, maximum: 0,
            decimals: 0, dirty_epsilon: 0
        });
    });

    it("refuses a target a Gauge would refuse, before any byte is produced", () => {
        const zero_id = compile_display_bundle(document(), { signals: SIGNALS, target: { ...TARGET, device_id: new Uint8Array(16) } });
        expect(zero_id.ok ? [] : zero_id.bundle_issues.map((issue) => issue.rule)).toContain("ID_INVALID");
        const short_hash = compile_display_bundle(document(), { signals: SIGNALS, target: { ...TARGET, dictionary_sha256: new Uint8Array(31) } });
        expect(short_hash.ok ? [] : short_hash.bundle_issues.map((issue) => issue.rule)).toContain("ID_INVALID");
        const hardware = compile_display_bundle(document(), { signals: SIGNALS, target: { ...TARGET, hardware: "h".repeat(33) } });
        expect(hardware.ok ? [] : hardware.bundle_issues.map((issue) => issue.rule)).toStrictEqual(["DECODE_FAILED"]);
    });

    it("refuses a style or font the Gauge's image lacks, when the Gauge says what it has", () => {
        const image = { gauge_styles: [2], value_fonts: [1], display_units: [0, 8] };
        const result = compile_display_bundle(document(), { signals: SIGNALS, target: TARGET, image });
        expect(result.ok ? [] : result.bundle_issues.map((issue) => issue.rule)).toStrictEqual(["STYLE_UNSUPPORTED"]);
    });

    it("refuses a document the validator refuses, and names its issues", () => {
        const scale = document().views[0]!.widgets[0]!.channels[0]!.scale;
        const result = compile_display_bundle(with_channel(document(), { scale: { ...scale, maximum: 1e39 } }), { signals: SIGNALS, target: TARGET });
        expect(result.ok).toBe(false);
        expect(result.issues.map((issue) => issue.code)).toContain("SCALE_INVALID");
    });

    it("refuses a model with a field a Gauge cannot narrow, rather than writing it", () => {
        const compiled = compile_display_bundle(document(), { signals: SIGNALS, target: TARGET });
        if (!compiled.ok) {
            throw new Error("the document must compile");
        }
        const wide = { ...compiled.model, default_view_index: 2 ** 32 };
        const encoded = encode_display_bundle(wide);
        expect(encoded.ok ? [] : encoded.issues.map((issue) => issue.rule)).toStrictEqual(["DECODE_FAILED"]);
    });
});
