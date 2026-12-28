// The `xy` reference run, built from a recorded session (EDITOR_NOTES, "The xy reference run").
//
// 1. The user picks a recorded session; the Console reads the widget's two signals from it, in
//    their dictionary units (`recording_series` over IPC).
// 2. `longest_rising_stretch()` proposes a time range: the longest stretch, in time, where x rises
//    without falling. The user may adjust it.
// 3. `build_reference_run()` converts the range into both channels' display units and resamples it
//    to at most 51 points, evenly spaced across the widget's x scale: one point at each of the 51
//    steps from the scale's minimum to its maximum that the run covers, y interpolated between the
//    samples on either side.
// 4. The run is stored in the widget with its source, so a later unit or scale change rebuilds it
//    from the session (`reference_run_needs_rebuild()`); the stored points are never converted.

import type { GaugeChannel, GaugeInstance, ReferencePoint } from "../domain/model";

/** One sample of the two signals, in their dictionary units; null when the recording had none. */
export interface SeriesSample {
    t_ms: number;
    x: number | null;
    y: number | null;
}

export interface TimeRange {
    start_ms: number;
    end_ms: number;
}

/** The most points a run holds, and the fewest it needs (design_rules, xy.reference_run). */
export const REFERENCE_RUN_MAX_POINTS = 51;
export const REFERENCE_RUN_MIN_POINTS = 2;

/**
 * The longest stretch, in time, where x never falls, and rises overall: a sample without x ends a
 * stretch. Ties go to the larger rise, then the earlier. Null when x never rises.
 */
export const longest_rising_stretch = (samples: readonly SeriesSample[]): TimeRange | null => {
    let best: { range: TimeRange; rise: number } | null = null;
    let start: SeriesSample | null = null;
    let previous: SeriesSample | null = null;
    const close = (): void => {
        if (start !== null && previous !== null && previous.x! > start.x!) {
            const range = { start_ms: start.t_ms, end_ms: previous.t_ms };
            const rise = previous.x! - start.x!;
            const length = range.end_ms - range.start_ms;
            const best_length = best === null ? -1 : best.range.end_ms - best.range.start_ms;
            if (best === null || length > best_length || (length === best_length && rise > best.rise)) {
                best = { range, rise };
            }
        }
    };
    for (const sample of samples) {
        if (sample.x === null || !Number.isFinite(sample.x)) {
            close();
            start = null;
            previous = null;
            continue;
        }
        if (previous !== null && sample.x < previous.x!) {
            close();
            start = sample;
        } else if (start === null) {
            start = sample;
        }
        previous = sample;
    }
    close();
    return (best as { range: TimeRange } | null)?.range ?? null;
};

export type ReferenceRunBuild =
    | { ok: true; points: ReferencePoint[] }
    | { ok: false; reason: string };

const to_display = (channel: GaugeChannel, value: number): number => channel.gain * value + channel.offset;

const clamp = (value: number, minimum: number, maximum: number): number => Math.min(maximum, Math.max(minimum, value));

/**
 * The run of `range` in display units, resampled onto the x scale's 51 steps. Only samples with
 * both signals count. Samples are ordered by x, and samples at the same x are averaged, so a range
 * the user widened past a dip still gives one y per step. A y outside its scale is held at its
 * end, as the Gauge draws it.
 */
export const build_reference_run = (
    samples: readonly SeriesSample[],
    range: TimeRange,
    x_channel: GaugeChannel,
    y_channel: GaugeChannel,
    max_points = REFERENCE_RUN_MAX_POINTS
): ReferenceRunBuild => {
    const x_min = x_channel.scale.minimum;
    const x_max = x_channel.scale.maximum;
    if (!(x_max > x_min)) {
        return { ok: false, reason: "The x channel's scale has no span." };
    }
    if (!(range.end_ms > range.start_ms)) {
        return { ok: false, reason: "The time range is empty." };
    }
    const sums = new Map<number, { y: number; count: number }>();
    for (const sample of samples) {
        if (sample.t_ms < range.start_ms || sample.t_ms > range.end_ms || sample.x === null || sample.y === null ||
            !Number.isFinite(sample.x) || !Number.isFinite(sample.y)) {
            continue;
        }
        const x = to_display(x_channel, sample.x);
        const entry = sums.get(x) ?? { y: 0, count: 0 };
        entry.y += to_display(y_channel, sample.y);
        entry.count += 1;
        sums.set(x, entry);
    }
    const run = [...sums.entries()].map(([x, entry]) => ({ x, y: entry.y / entry.count })).sort((left, right) => left.x - right.x);
    if (run.length < 2) {
        return { ok: false, reason: "The range holds fewer than two samples of both signals." };
    }
    const first = run[0]!.x;
    const last = run[run.length - 1]!.x;
    const steps = Math.max(2, max_points);
    const points: ReferencePoint[] = [];
    let segment = 0;
    for (let index = 0; index < steps; index++) {
        // The last step is the maximum itself, not a sum that may overshoot it.
        const x = index === steps - 1 ? x_max : x_min + (index * (x_max - x_min)) / (steps - 1);
        if (x < first || x > last) {
            continue;
        }
        while (segment < run.length - 2 && run[segment + 1]!.x < x) {
            segment++;
        }
        const left = run[segment]!;
        const right = run[segment + 1]!;
        const y = right.x === left.x ? right.y : left.y + ((x - left.x) / (right.x - left.x)) * (right.y - left.y);
        points.push({ x, y: clamp(y, y_channel.scale.minimum, y_channel.scale.maximum) });
    }
    if (points.length < REFERENCE_RUN_MIN_POINTS) {
        return {
            ok: false,
            reason: `The run covers ${String(points.length)} of the x scale's ${String(steps)} steps; it needs ${String(REFERENCE_RUN_MIN_POINTS)}. Widen the range, or narrow the scale.`
        };
    }
    return { ok: true, points };
};

/** Whether an edit changed what a stored run was built from: either channel's signal, unit,
 * conversion or scale. Then the Console rebuilds it from its session. */
export const reference_run_needs_rebuild = (before: GaugeInstance, after: GaugeInstance): boolean => {
    if (after.kind !== "xy" || after.reference_run.length === 0 || after.reference_source === undefined) {
        return false;
    }
    const inputs = (widget: GaugeInstance): string => JSON.stringify(widget.channels.slice(0, 2).map((channel) =>
        [channel.signal_name, channel.unit, channel.gain, channel.offset, channel.scale.minimum, channel.scale.maximum]));
    return inputs(before) !== inputs(after);
};

/** The widget with a run and its source, or with neither. */
export const with_reference_run = (widget: GaugeInstance, points: readonly ReferencePoint[], source: GaugeInstance["reference_source"]): GaugeInstance => {
    const rest: GaugeInstance = { ...widget };
    delete rest.reference_source;
    return {
        ...rest,
        reference_run: points.map((point) => ({ ...point })),
        ...(source === undefined || points.length === 0 ? {} : { reference_source: { ...source } })
    };
};
