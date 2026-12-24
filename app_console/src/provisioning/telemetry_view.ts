// What `provision_cli watch` prints: one line per TelemetryEvent, with the dictionary's names.
//
// The device decides what may be shown. Each signal carries `valid` and each acquisition group
// `stale` (invariant 2): an invalid signal is printed as no data, never as a number, and a
// stale group says so with the Hub's age and prints every member as no data (D-084). Times and ages are the Hub's, as the Bridge carries
// them (D-069).
//
// The labels come from the canonical dictionary text, and only from text whose SHA-256 is the
// identity the event names. An event under another dictionary prints nothing but that fact
// (invariant 1). This reader takes names and units only: the device's parser is the authority
// on whether a dictionary is well formed, and the subscription already asked the device to
// refuse any other dictionary.

import { createHash } from "node:crypto";

import type { TelemetryEvent } from "../protocol/messages";

export const CANONICAL_FORM_V1 = "obduck/sigdict-canonical/v1";

/** The stale/unknown age sentinel the firmware uses for a group never heard. */
export const AGE_UNKNOWN = 0xffff;

export interface SlotLabel {
    name: string;
    unit: string;
    /** The group's index, in the canonical order the device's parser assigns. */
    group: number;
}

export interface DictionaryLabels {
    name: string;
    identity: Uint8Array;
    /** Group names by index. */
    groups: string[];
    /** Active slots only. A retired slot is a tombstone and never named. */
    slots: Map<number, SlotLabel>;
    /** Each group's max age by index: the smallest `max_age_ms` its active members declare
     * (D-084 (2)), or null when none declares one. */
    group_max_age_ms: (number | null)[];
}

const hex = (bytes: Uint8Array): string => Buffer.from(bytes).toString("hex");

export const read_dictionary_labels = (text: Uint8Array): DictionaryLabels => {
    const lines = Buffer.from(text).toString("latin1").split("\n");
    if (lines[0] !== CANONICAL_FORM_V1) {
        throw new Error(`not a canonical dictionary: the first line is not ${CANONICAL_FORM_V1}`);
    }
    const values = new Map<string, string>();
    const groups: string[] = [];
    for (const line of lines.slice(1)) {
        const equals = line.indexOf("=");
        if (equals <= 0) {
            continue;
        }
        const key = line.slice(0, equals);
        values.set(key, line.slice(equals + 1));
        const group = /^group\.([^.]+)\.rate_hz$/u.exec(key);
        if (group?.[1] !== undefined) {
            groups.push(group[1]);
        }
    }
    const slots = new Map<number, SlotLabel>();
    const group_max_age_ms: (number | null)[] = groups.map(() => null);
    for (const [key, value] of values) {
        const slot = /^slot\.(\d{3})\.status$/u.exec(key);
        if (slot?.[1] === undefined || value !== "active") {
            continue;
        }
        const prefix = `slot.${slot[1]}`;
        const group = groups.indexOf(values.get(`${prefix}.group`) ?? "");
        slots.set(Number(slot[1]), {
            name: values.get(`${prefix}.name`) ?? `slot ${slot[1]}`,
            unit: values.get(`${prefix}.unit`) ?? "",
            group
        });
        // D-084 (2): a group is as strict as its strictest member.
        const max_age_ms = Number(values.get(`${prefix}.max_age_ms`));
        const strictest = group_max_age_ms[group] ?? null;
        if (group >= 0 && Number.isFinite(max_age_ms) && (strictest === null || max_age_ms < strictest)) {
            group_max_age_ms[group] = max_age_ms;
        }
    }
    return {
        name: values.get("dictionary.name") ?? "unnamed",
        identity: Uint8Array.from(createHash("sha256").update(text).digest()),
        groups,
        slots,
        group_max_age_ms
    };
};

const format_value = (value: number, unit: string): string => {
    const shown = unit === "bool" ? String(Math.round(value)) : value.toFixed(2);
    return unit === "" ? shown : `${shown} ${unit}`;
};

export const format_event = (event: TelemetryEvent, labels: DictionaryLabels): string => {
    const hub_time = `hub t=${(event.monotonic_us / 1e6).toFixed(6)} s`;
    if (hex(event.dictionary_sha256) !== hex(labels.identity)) {
        return `${hub_time}  REFUSED: the event names dictionary ${hex(event.dictionary_sha256)}, not ${labels.name}`;
    }
    const parts: string[] = [];
    for (const age of event.ages) {
        const name = labels.groups[age.acquisition_group] ?? `group ${String(age.acquisition_group)}`;
        // D-084: a group is one acquisition event, so a stale group blanks every member
        // together, whatever an individual signal's `valid` says (invariant 2).
        const stale = age.stale || age.age_ms >= AGE_UNKNOWN;
        let head: string;
        if (age.age_ms >= AGE_UNKNOWN) {
            head = `${name} STALE (never heard)`;
        } else if (age.stale) {
            head = `${name} STALE (age ${String(age.age_ms)} ms)`;
        } else {
            head = `${name} age ${String(age.age_ms)} ms`;
        }
        const members = event.signals
            .filter((signal) => signal.acquisition_group === age.acquisition_group)
            .map((signal) => {
                const label = labels.slots.get(signal.slot);
                const signal_name = label?.name ?? `slot ${String(signal.slot)}`;
                return signal.valid && !stale
                    ? `${signal_name} ${format_value(signal.value, label?.unit ?? "")}`
                    : `${signal_name} --`;
            });
        parts.push(members.length === 0 ? head : `${head}: ${members.join(", ")}`);
    }
    const dropped = event.dropped_since_last > 0 ? `  (${String(event.dropped_since_last)} dropped)` : "";
    return `${hub_time}  ${parts.join(" | ")}${dropped}`;
};
