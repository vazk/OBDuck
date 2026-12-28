// Named signals out of a recording, as a time series: what the gauge designer builds an `xy`
// reference run from (EDITOR_NOTES, "The xy reference run").
//
// One sample per event record, at its `console_ms`, with each requested signal's value in its
// dictionary unit, or null where the event had none: the signal invalid, its group stale (a stale
// group's members are no data whatever the device marked), or the signal absent. Nothing is
// interpolated or invented here; the designer decides what a gap means.

import { scan_recording_file } from "./recording_files";
import type { RecordingRecord } from "./recording_format";

/** The most samples one series returns. A longer recording is cut at that many, and says so. */
export const MAX_SERIES_SAMPLES = 200000;

export interface RecordingSeries {
    signal_names: string[];
    /** Requested names no event of the recording carried. */
    missing_signals: string[];
    samples: { t_ms: number; values: (number | null)[] }[];
    /** The recording had more events than `MAX_SERIES_SAMPLES`; the rest were left out. */
    truncated: boolean;
    dictionary_sha256_hex: string;
}

/** Accumulates the samples of `signal_names` from records, a batch at a time. */
export class SeriesCollector {
    readonly #names: readonly string[];
    readonly #seen = new Set<string>();
    readonly samples: RecordingSeries["samples"] = [];
    truncated = false;

    constructor(signal_names: readonly string[]) {
        this.#names = [...signal_names];
    }

    add(records: readonly RecordingRecord[]): void {
        for (const record of records) {
            if (record.type !== "event") {
                continue;
            }
            if (this.samples.length >= MAX_SERIES_SAMPLES) {
                this.truncated = true;
                return;
            }
            const stale = new Set(record.groups.filter((group) => group.stale).map((group) => group.group));
            const values = this.#names.map((name) => {
                const signal = record.signals.find((candidate) => candidate.name === name);
                if (signal === undefined) {
                    return null;
                }
                this.#seen.add(name);
                return signal.valid && !stale.has(signal.group) ? signal.value : null;
            });
            this.samples.push({ t_ms: record.console_ms, values });
        }
    }

    missing(): string[] {
        return this.#names.filter((name) => !this.#seen.has(name));
    }
}

/** The series of `signal_names` in the recording at `path`, streamed. */
export const read_recording_series = async (path: string, signal_names: readonly string[]): Promise<RecordingSeries> => {
    const collector = new SeriesCollector(signal_names);
    const scanned = await scan_recording_file(path, async (_header, records) => {
        collector.add(records);
        return Promise.resolve();
    });
    return {
        signal_names: [...signal_names],
        missing_signals: collector.missing(),
        samples: collector.samples,
        truncated: collector.truncated,
        dictionary_sha256_hex: scanned.header.dictionary.sha256_hex
    };
};
