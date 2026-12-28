import { describe, expect, it } from "vitest";

import { reference_run_is_valid } from "../compiler/bundle_rules";
import type { GaugeChannel } from "../domain/model";
import { validate_display_document } from "../domain/validation";
import { apply_unit } from "./flow";
import {
    build_reference_run,
    longest_rising_stretch,
    reference_run_needs_rebuild,
    with_reference_run,
    type SeriesSample
} from "./reference_run";
import { CONTEXT, document_of, gauge_of, record_of } from "./test_support";

const STYLE = record_of("rounded_ring");
const [XY] = gauge_of("xy_trace", STYLE);
const X = XY!.channels[0]!;
// The y channel shown in kPa, 0 to 300, so the samples read as they are.
const Y: GaugeChannel = { ...XY!.channels[1]!, unit: "kPa", gain: 1, offset: 0, scale: { minimum: 0, maximum: 300, decimals: 0, dirty_epsilon: 1 }, warn_hi: null };

/** rpm rising from 2000 to 7000 over 5 s, boost following it, then a lift and a short second rise. */
const pull = (): SeriesSample[] => {
    const samples: SeriesSample[] = [];
    for (let t = 0; t <= 5000; t += 50) {
        const rpm = 2000 + t;
        samples.push({ t_ms: 1000 + t, x: rpm, y: 100 + (rpm - 2000) / 50 });
    }
    samples.push({ t_ms: 6100, x: 4000, y: 120 });
    for (let t = 0; t <= 1000; t += 50) {
        samples.push({ t_ms: 6150 + t, x: 4000 + t, y: 130 });
    }
    return samples;
};

describe("the proposed time range", () => {
    it("is the longest stretch where x rises without falling", () => {
        expect(longest_rising_stretch(pull())).toStrictEqual({ start_ms: 1000, end_ms: 6000 });
    });

    it("lets a flat step continue a stretch, and a gap in x end it", () => {
        const samples: SeriesSample[] = [
            { t_ms: 0, x: 1, y: 0 }, { t_ms: 10, x: 1, y: 0 }, { t_ms: 20, x: 2, y: 0 },
            { t_ms: 30, x: null, y: 0 },
            { t_ms: 40, x: 3, y: 0 }, { t_ms: 70, x: 4, y: 0 }
        ];
        expect(longest_rising_stretch(samples)).toStrictEqual({ start_ms: 40, end_ms: 70 });
        expect(longest_rising_stretch(samples.slice(0, 3))).toStrictEqual({ start_ms: 0, end_ms: 20 });
    });

    it("is null when x never rises", () => {
        expect(longest_rising_stretch([{ t_ms: 0, x: 5, y: 1 }, { t_ms: 10, x: 5, y: 1 }, { t_ms: 20, x: 4, y: 1 }])).toBeNull();
        expect(longest_rising_stretch([])).toBeNull();
    });
});

describe("the resampled run", () => {
    it("has at most 51 points, evenly spaced across the x scale, in display units", () => {
        // xy_trace's x scale is rpm_pull, 2000 to 7000: 100 rpm per step.
        const built = build_reference_run(pull(), { start_ms: 1000, end_ms: 6000 }, X, Y);
        expect(built.ok).toBe(true);
        const points = built.ok ? built.points : [];
        expect(points).toHaveLength(51);
        expect(points[0]).toStrictEqual({ x: 2000, y: 100 });
        expect(points[1]!.x).toBe(2100);
        expect(points[50]).toStrictEqual({ x: 7000, y: 200 });
        expect(points[25]!.y).toBeCloseTo(150);
        expect(reference_run_is_valid(points, X.scale, Y.scale)).toBe(true);
    });

    it("keeps only the steps the run covers, and converts both channels", () => {
        const bar_y: GaugeChannel = { ...Y, unit: "bar", gain: 0.01, offset: -1.013, scale: { minimum: -1, maximum: 2, decimals: 2, dirty_epsilon: 0.01 } };
        const built = build_reference_run(pull(), { start_ms: 1000, end_ms: 3500 }, X, bar_y);
        const points = built.ok ? built.points : [];
        expect(points.map((point) => point.x)).toStrictEqual(Array.from({ length: 26 }, (_, index) => 2000 + index * 100));
        expect(points[0]!.y).toBeCloseTo(100 * 0.01 - 1.013);
    });

    it("averages samples at one x, and holds y at its scale's end", () => {
        const samples: SeriesSample[] = [
            { t_ms: 0, x: 2000, y: 100 }, { t_ms: 10, x: 2000, y: 200 },
            { t_ms: 20, x: 7000, y: 900 }
        ];
        const built = build_reference_run(samples, { start_ms: 0, end_ms: 20 }, X, Y);
        const points = built.ok ? built.points : [];
        expect(points[0]).toStrictEqual({ x: 2000, y: 150 });
        expect(points[50]).toStrictEqual({ x: 7000, y: Y.scale.maximum });
    });

    it("refuses a range that covers fewer than two steps, saying what to change", () => {
        const built = build_reference_run(pull(), { start_ms: 1000, end_ms: 1080 }, X, Y);
        expect(built).toMatchObject({ ok: false });
        expect(built.ok ? "" : built.reason).toMatch(/covers 1 of the x scale's 51 steps/u);
        expect(build_reference_run(pull(), { start_ms: 10, end_ms: 20 }, X, Y)).toMatchObject({ ok: false });
        expect(build_reference_run(pull(), { start_ms: 20, end_ms: 20 }, X, Y)).toStrictEqual({ ok: false, reason: "The time range is empty." });
    });

    it("is stored in the widget with its session, and the document stays valid", () => {
        const built = build_reference_run(pull(), { start_ms: 1000, end_ms: 6000 }, X, Y);
        const widget = with_reference_run({ ...XY!, channels: [X, Y] }, built.ok ? built.points : [], { recording_id: "20261224T153012Z-a1b2c3", start_ms: 1000, end_ms: 6000 });
        expect(widget.reference_source).toStrictEqual({ recording_id: "20261224T153012Z-a1b2c3", start_ms: 1000, end_ms: 6000 });
        expect(validate_display_document(document_of([widget], [STYLE]), { signals: CONTEXT.signals }).valid).toBe(true);
        const cleared = with_reference_run(widget, [], undefined);
        expect(cleared.reference_run).toStrictEqual([]);
        expect(cleared.reference_source).toBeUndefined();
    });
});

describe("rebuilding the run", () => {
    it("is needed when a unit or a scale changes, and not for a label", () => {
        const built = build_reference_run(pull(), { start_ms: 1000, end_ms: 6000 }, X, Y);
        const widget = with_reference_run({ ...XY!, channels: [X, Y] }, built.ok ? built.points : [], { recording_id: "20261224T153012Z-a1b2c3", start_ms: 1000, end_ms: 6000 });
        const view = { id: "view-1", name: "Main", widgets: [widget] };
        const boost = CONTEXT.catalogue.quantities.find((quantity) => quantity.id === "pressure_boost")!;
        const [in_bar] = apply_unit(view, widget.id, 1, { quantity: boost, unit: "psi", preset: CONTEXT.catalogue.presets.find((preset) => preset.id === "boost") });
        expect(reference_run_needs_rebuild(widget, in_bar!)).toBe(true);
        const rescaled = { ...widget, channels: [{ ...X, scale: { ...X.scale, maximum: 8000 } }, Y] };
        expect(reference_run_needs_rebuild(widget, rescaled)).toBe(true);
        const relabelled = { ...widget, channels: [{ ...X, label: "RPM" }, Y] };
        expect(reference_run_needs_rebuild(widget, relabelled)).toBe(false);
        expect(reference_run_needs_rebuild(XY!, { ...XY!, channels: [{ ...X, scale: { ...X.scale, maximum: 8000 } }, Y] })).toBe(false);
    });
});
