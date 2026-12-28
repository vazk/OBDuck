import { describe, expect, it } from "vitest";

import { custom_of, gauge_of, record_of } from "../designer/test_support";
import { DEFAULT_PREVIEW_CONTROL, view_preview, type PreviewControl } from "../designer/preview_state";
import type { GaugeInstance } from "../domain/model";
import {
    envelope_with,
    gforce_direction,
    gforce_trail,
    SAMPLE_ENVELOPE,
    scene_of,
    STRIP_SAMPLES,
    strip_series,
    XY_BINS
} from "./scene";

const preview_of = (widget: GaugeInstance, control: Partial<PreviewControl> = {}) =>
    view_preview({ id: "view-1", name: "Main", widgets: [widget] }, { ...DEFAULT_PREVIEW_CONTROL, ...control }, [], () => 0).widgets[0]!;

describe("a scene from the designer's preview", () => {
    it("carries the widget's bounds, the record's palette and its style's tables", () => {
        const style = record_of("glow_arc");
        const [dial] = gauge_of("boost_centre_zero", style);
        const scene = scene_of(dial!, preview_of(dial!), style);
        expect(scene.tables.style_id).toBe("glow_arc");
        expect([scene.x, scene.y, scene.w, scene.h]).toStrictEqual([dial!.bounds.x, dial!.bounds.y, dial!.bounds.width, dial!.bounds.height]);
        expect(scene.palette.roles.accent).toBe("#00E5FF");
        expect(scene.palette.blends.glow_outer_accent).toBeDefined();
        expect(scene.palette.value_scale).toBe(0.72);
        expect(scene.spec[0]).toMatchObject({ unit_text: "bar", minimum: -1, maximum: 2, origin: 0 });
    });

    it("judges each channel as the preview did: value, warning and scale end", () => {
        const style = record_of("rounded_ring");
        const [dial] = gauge_of("boost_centre_zero", style);
        const over = scene_of(dial!, preview_of(dial!, { value: { kind: "over_range" } }), style);
        expect(over.live[0]).toMatchObject({ state: "value", warning: true, beyond: "above" });
        const missing = scene_of(dial!, preview_of(dial!, { mode: "no_data" }), style);
        expect(missing.live[0]).toMatchObject({ state: "no_data", value: null });
        // The peak hold stays in no data, and a dial shows it.
        expect(missing.live[0]!.peak).not.toBeNull();
    });

    it("gives a strip 60 samples that end on the value, and gaps the last fifth in no data", () => {
        const style = record_of("rounded_ring");
        const strip = custom_of("strip", style);
        const scene = scene_of(strip, preview_of(strip, { value: { kind: "position", position: 0.3 } }), style);
        expect(scene.strip).toHaveLength(STRIP_SAMPLES);
        const channel = strip.channels[0]!;
        expect(scene.strip[STRIP_SAMPLES - 1]).toBeCloseTo(channel.scale.minimum + 0.3 * (channel.scale.maximum - channel.scale.minimum));
        const missing = scene_of(strip, preview_of(strip, { mode: "no_data" }), style);
        expect(missing.strip.slice(48).every((sample) => sample === null)).toBe(true);
        expect(missing.strip.slice(0, 48).every((sample) => sample !== null)).toBe(true);
        expect(scene_of(strip, preview_of(strip, { mode: "blocked" }), style).strip).toHaveLength(0);
    });

    it("gives a gforce a trail to the reading and an envelope that holds it; no data keeps only the envelope", () => {
        const style = record_of("rounded_ring");
        const gforce = custom_of("gforce", style);
        const scene = scene_of(gforce, preview_of(gforce, { value: { kind: "position", position: 0.9 } }), style);
        const x = scene.live[0]!.value!;
        const y = scene.live[1]!.value!;
        expect(scene.trail[scene.trail.length - 1]).toStrictEqual({ x, y });
        expect(scene.envelope![gforce_direction(x, y)]).toBeGreaterThanOrEqual(Math.hypot(x, y) - 1e-9);
        const missing = scene_of(gforce, preview_of(gforce, { mode: "no_data" }), style);
        expect(missing.trail).toHaveLength(0);
        expect(missing.envelope).toStrictEqual(SAMPLE_ENVELOPE);
    });

    it("gives an xy a trace up to the current x, following its reference run when it has one", () => {
        const style = record_of("rounded_ring");
        const base = custom_of("xy", style);
        const xy: GaugeInstance = { ...base, reference_run: [{ x: base.channels[0]!.scale.minimum, y: 0 }, { x: base.channels[0]!.scale.maximum, y: 1 }] };
        const scene = scene_of(xy, preview_of(xy, { value: { kind: "position", position: 0.5 } }), style);
        expect(scene.trace).toHaveLength(XY_BINS);
        expect(scene.trace!.slice(0, 26).every((bin) => bin !== null)).toBe(true);
        expect(scene.trace!.slice(26).every((bin) => bin === null)).toBe(true);
        expect(scene.reference).toBe(xy.reference_run);
        expect(scene_of(xy, preview_of(xy, { mode: "no_data" }), style).trace).toBeNull();
    });
});

describe("records", () => {
    it("names gforce directions clockwise from straight ahead, as gauge_ui does", () => {
        expect(gforce_direction(0, 1)).toBe(0);
        expect(gforce_direction(1, 0)).toBe(3);
        expect(gforce_direction(0, -1)).toBe(6);
        expect(gforce_direction(-1, 0)).toBe(9);
        expect(gforce_direction(0, 0)).toBe(0);
    });

    it("grows an envelope only where a reading is larger", () => {
        const grown = envelope_with(SAMPLE_ENVELOPE, [{ x: 1.4, y: 0 }, { x: 0, y: 0.1 }]);
        expect(grown[3]).toBe(1.4);
        expect(grown[0]).toBe(SAMPLE_ENVELOPE[0]);
    });

    it("ends a strip series and a trail on the value", () => {
        expect(strip_series(60, 0.42, 0.9).at(-1)).toBe(0.42);
        expect(gforce_trail(0.5, -0.2, 8)).toHaveLength(8);
        expect(gforce_trail(0.5, -0.2, 8).at(-1)).toStrictEqual({ x: 0.5, y: -0.2 });
    });
});
