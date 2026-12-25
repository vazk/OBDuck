import { describe, expect, it } from "vitest";

import { create_display_document } from "../domain/defaults";
import type { DisplayDocument, GaugeInstance, GaugeKind, SignalCatalogEntry } from "../domain/model";
import { DISPLAY_PROFILES, DISPLAY_PROFILE_IDS } from "../domain/profiles";
import { FIRMWARE_LAYOUT_LIMITS } from "../domain/validation";
import { DisplayBundle } from "../../protocol/generated/display";
import { validate_bundle_model } from "./bundle_rules";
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
}

const KINDS: readonly GaugeKind[] = ["dial", "number", "bar", "lamp"];
const PRINTABLE = " !#$%&*+-/0123456789=ABCDEFGHIJKLMNOPQRSTUVWXYZ_abcdefghijklmnopqrstuvwxyz~";

const random_text = (random: Random, length: number): string =>
    Array.from({ length }, () => PRINTABLE[random.below(PRINTABLE.length)]).join("");

/** A random document the validator accepts: up to the bounds, in a random profile. */
const random_document = (random: Random, seed: number): DisplayDocument => {
    const profiles = Object.values(DISPLAY_PROFILES);
    const profile = profiles[random.below(profiles.length)]!;
    const base = create_display_document({ id: `doc-${String(seed)}`, name: "Random", display_profile_id: profile.id });
    const styles = Array.from({ length: 1 + random.below(FIRMWARE_LAYOUT_LIMITS.max_styles_per_layout) }, (_, index) => ({
        id: `style-${String(index)}`,
        name: `Style ${String(index)}`,
        kind: KINDS[index % KINDS.length]!,
        colors: {
            background_rgb: random.below(0x1000000),
            foreground_rgb: random.below(0x1000000),
            accent_rgb: random.below(0x1000000),
            muted_rgb: random.below(0x1000000),
            warning_rgb: random.below(0x1000000)
        }
    }));
    const views = Array.from({ length: 1 + random.below(FIRMWARE_LAYOUT_LIMITS.max_views_per_layout) }, (_, view_index) => ({
        id: `view-${String(view_index)}`,
        name: random_text(random, 1 + random.below(FIRMWARE_LAYOUT_LIMITS.view_name_utf8_bytes)).replace(/^ /u, "V"),
        widgets: Array.from({ length: random.below(FIRMWARE_LAYOUT_LIMITS.max_widgets_per_view + 1) }, (_, widget_index): GaugeInstance => {
            const style = styles[random.below(styles.length)]!;
            const signal = style.kind === "lamp" ? SIGNALS[2]! : SIGNALS[random.below(2)]!;
            const minimum = random.below(4) === 0 ? 0 : random.float(-1e6, 1e6);
            const width = 1 + random.below(profile.width_px);
            const height = 1 + random.below(profile.height_px);
            return {
                id: `w-${String(view_index)}-${String(widget_index)}`,
                kind: style.kind,
                style_id: style.id,
                label: random_text(random, random.below(FIRMWARE_LAYOUT_LIMITS.label_utf8_bytes + 1)),
                signal: { signal_name: signal.name, expected_unit: random.below(2) === 0 ? "" : signal.unit },
                scale: {
                    minimum,
                    maximum: minimum + 1 + random.float(0, 1e6),
                    decimals: random.below(FIRMWARE_LAYOUT_LIMITS.max_decimals + 1),
                    dirty_epsilon: random.below(3) === 0 ? 0 : random.float(0, 100)
                },
                bounds: {
                    x: random.below(profile.width_px - width + 1),
                    y: random.below(profile.height_px - height + 1),
                    width,
                    height
                }
            };
        })
    }));
    return { ...base, styles, views, default_view_id: views[random.below(views.length)]!.id, follow_group: random.below(2) === 0 };
};

describe("encode_display_bundle under seeded random documents", () => {
    it("compiles, stays within the largest encoding, decodes back and encodes identically twice", () => {
        const random = new Random(0x0d15b0de);
        let largest = 0;
        for (let seed = 0; seed < 400; seed += 1) {
            const document = random_document(random, seed);
            const compiled = compile_display_bundle(document, { signals: SIGNALS, target: TARGET });
            if (!compiled.ok) {
                throw new Error(`seed ${String(seed)}: ${JSON.stringify([compiled.issues, compiled.bundle_issues])}`);
            }
            largest = Math.max(largest, compiled.bytes.length);
            expect(compiled.bytes.length).toBeLessThanOrEqual(9414);
            const again = compile_display_bundle(document, { signals: SIGNALS, target: TARGET });
            expect(again.ok && Buffer.from(again.bytes).equals(Buffer.from(compiled.bytes))).toBe(true);

            // What a Gauge would decode is what was compiled, every float as binary32.
            const decoded = DisplayBundle.decode(compiled.bytes);
            expect(decoded.views.length).toBe(compiled.model.views.length);
            decoded.views.forEach((view, view_index) => {
                view.widgets.forEach((widget, widget_index) => {
                    const source = compiled.model.views[view_index]!.widgets[widget_index]!;
                    expect(widget.scale?.minimum).toBe(Math.fround(source.scale!.minimum));
                    expect(widget.scale?.maximum).toBe(Math.fround(source.scale!.maximum));
                    expect(widget.style_index).toBe(source.style_index);
                    expect(widget.signal).toStrictEqual(source.signal);
                });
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
                widgets: [{
                    id: "rpm",
                    kind: "number",
                    style_id: "technical-number",
                    label: "RPM",
                    signal: { signal_name: "engine_rpm", expected_unit: "rpm" },
                    scale: { minimum: 0, maximum: 8000, decimals: 0, dirty_epsilon: 25 },
                    bounds: { x: 83, y: 183, width: 300, height: 100 }
                }]
            }]
        };
    };

    it("writes -0 as +0, so a document's -0 and +0 are the same bundle", () => {
        const plus = compile_display_bundle(document(), { signals: SIGNALS, target: TARGET });
        const with_minus = document();
        const widget = with_minus.views[0]!.widgets[0]!;
        const minus = compile_display_bundle(
            { ...with_minus, views: [{ ...with_minus.views[0]!, widgets: [{ ...widget, scale: { ...widget.scale, minimum: -0 } }] }] },
            { signals: SIGNALS, target: TARGET }
        );
        expect(plus.ok && minus.ok).toBe(true);
        if (plus.ok && minus.ok) {
            expect(Buffer.from(minus.bytes).equals(Buffer.from(plus.bytes))).toBe(true);
        }
    });

    it("refuses a target a Gauge would refuse, before any byte is produced", () => {
        const zero_id = compile_display_bundle(document(), { signals: SIGNALS, target: { ...TARGET, device_id: new Uint8Array(16) } });
        expect(zero_id.ok ? [] : zero_id.bundle_issues.map((issue) => issue.rule)).toContain("ID_INVALID");
        const short_hash = compile_display_bundle(document(), { signals: SIGNALS, target: { ...TARGET, dictionary_sha256: new Uint8Array(31) } });
        expect(short_hash.ok ? [] : short_hash.bundle_issues.map((issue) => issue.rule)).toContain("ID_INVALID");
        const hardware = compile_display_bundle(document(), { signals: SIGNALS, target: { ...TARGET, hardware: "café" } });
        expect(hardware.ok ? [] : hardware.bundle_issues.map((issue) => issue.rule)).toContain("HARDWARE_INVALID");
    });

    it("refuses a document the validator refuses, and names its issues", () => {
        const bad = document();
        const widget = bad.views[0]!.widgets[0]!;
        const result = compile_display_bundle(
            { ...bad, views: [{ ...bad.views[0]!, widgets: [{ ...widget, scale: { ...widget.scale, maximum: 1e39 } }] }] },
            { signals: SIGNALS, target: TARGET }
        );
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
