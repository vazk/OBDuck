// A recording as CSV: one row per record, one column per signal name.
//
// The columns come from the recording's own dictionary (its header's canonical text, whose hash
// the reader has already checked), one per active slot in slot order. A cell holds a value only
// when it may be shown as one (invariant 2, D-084 (2)): the device marked the signal valid, its
// group was not stale, the group has an age, and that age is within the group's max age (its
// strictest member's `max_age_ms`). Everything else is an empty cell, never a number.
//
// Markers, link changes and the end record are rows too, with their kind and words in the `note`
// column and no values. A note that a spreadsheet would read as a formula is prefixed with `'`.

import { read_dictionary_labels } from "../provisioning/telemetry_view";
import { dictionary_bytes_of } from "./recording_format";
import type { EventRecord, RecordingHeader, RecordingRecord } from "./recording_format";

export const CSV_FIXED_COLUMNS = [
    "kind",
    "console_ms",
    "hub_monotonic_us",
    "sequence",
    "device_dropped_since_last",
    "console_dropped_since_last",
    "note"
] as const;

const csv_cell = (text: string): string => (/[",\r\n]/u.test(text) ? `"${text.replace(/"/gu, "\"\"")}"` : text);

/** Operator text in a cell: quoted when it must be, and never read as a formula. */
const text_cell = (text: string): string => csv_cell(/^[=+\-@\t\r]/u.test(text) ? `'${text}` : text);

const row_of = (cells: string[]): string => `${cells.join(",")}\r\n`;

export class RecordingCsv {
    readonly columns: string[];
    readonly #slots: number[];
    readonly #group_max_age_ms: (number | null)[];
    #rows = 0;

    constructor(header: RecordingHeader) {
        const labels = read_dictionary_labels(dictionary_bytes_of(header));
        this.#slots = Array.from(labels.slots.keys()).sort((left, right) => left - right);
        this.#group_max_age_ms = labels.group_max_age_ms;
        this.columns = [...CSV_FIXED_COLUMNS, ...this.#slots.map((slot) => labels.slots.get(slot)?.name ?? `slot ${String(slot)}`)];
    }

    /** Data rows written so far, the header row not counted. */
    get rows(): number {
        return this.#rows;
    }

    header_row(): string {
        return row_of(this.columns.map(csv_cell));
    }

    row(record: RecordingRecord): string {
        this.#rows += 1;
        const empty_values = this.#slots.map(() => "");
        const at = String(record.console_ms);
        switch (record.type) {
            case "event":
                return row_of([
                    "event",
                    at,
                    String(record.hub_monotonic_us),
                    String(record.sequence),
                    String(record.dropped_since_last),
                    String(record.console_dropped_since_last),
                    "",
                    ...this.#values_of(record)
                ]);
            case "marker":
                return row_of(["marker", at, "", "", "", "", text_cell(record.label), ...empty_values]);
            case "link":
                return row_of(["link", at, "", "", "", "", text_cell(record.message === null ? record.state : `${record.state}: ${record.message}`), ...empty_values]);
            case "end":
                return row_of(["end", at, "", "", "", "", text_cell(record.message === null ? record.reason : `${record.reason}: ${record.message}`), ...empty_values]);
        }
    }

    #values_of(record: EventRecord): string[] {
        const shown = new Map<number, number>();
        for (const signal of record.signals) {
            const group = record.groups.find((candidate) => candidate.group === signal.group);
            const max_age_ms = this.#group_max_age_ms[signal.group] ?? null;
            const current = group !== undefined && !group.stale && group.age_ms !== null &&
                max_age_ms !== null && group.age_ms <= max_age_ms;
            if (current && signal.valid && signal.value !== null) {
                shown.set(signal.slot, signal.value);
            }
        }
        return this.#slots.map((slot) => {
            const value = shown.get(slot);
            return value === undefined ? "" : String(value);
        });
    }
}
