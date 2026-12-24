// What `provision_cli watch` prints, from the committed dictionary and decoded events.
//
// The labels are names and units only. Whether a value may be shown is the device's call,
// carried in each signal's `valid` and each group's `stale`; this view never shows a number
// the event marked invalid or any member of a stale group (D-084), and never shows any value
// under a dictionary other than the one it was given (invariant 1).

import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import { resolve } from "node:path";

import { describe, expect, it } from "vitest";

import type { TelemetryEvent } from "../protocol/messages";
import { format_event, read_dictionary_labels } from "./telemetry_view";

const DICTIONARY = readFileSync(resolve(__dirname, "../../../schema/generated/sigdict_canonical_v1.txt"));
const IDENTITY = Uint8Array.from(createHash("sha256").update(DICTIONARY).digest());

const event = (overrides: Partial<TelemetryEvent> = {}): TelemetryEvent => ({
    dictionary_sha256: IDENTITY,
    monotonic_us: 12_345_678,
    signals: [
        { slot: 0, value: 3012.5, acquisition_group: 0, valid: true },
        { slot: 2, value: 17.25, acquisition_group: 0, valid: true },
        { slot: 1, value: 0, acquisition_group: 1, valid: false },
        { slot: 3, value: 0, acquisition_group: 2, valid: false },
        { slot: 7, value: 1, acquisition_group: 2, valid: true }
    ],
    ages: [
        { acquisition_group: 0, age_ms: 3, stale: false },
        { acquisition_group: 1, age_ms: 260, stale: true },
        { acquisition_group: 2, age_ms: 1600, stale: true }
    ],
    dropped_since_last: 0,
    sequence: 9,
    ...overrides
});

describe("the dictionary's labels", () => {
    it("names every slot and group of the committed dictionary, in the device's group order", () => {
        const labels = read_dictionary_labels(DICTIONARY);
        expect(labels.name).toBe("obduck_mvp");
        expect(labels.groups).toEqual(["passive_engine", "passive_vehicle", "polled_obd"]);
        expect(labels.slots.get(0)).toEqual({ name: "engine_rpm", unit: "rpm", group: 0 });
        expect(labels.slots.get(7)).toEqual({ name: "mil_on", unit: "bool", group: 2 });
        expect(labels.slots.size).toBe(8);
        expect(Buffer.from(labels.identity).toString("hex")).toBe(Buffer.from(IDENTITY).toString("hex"));
    });

    it("refuses text that is not a canonical v1 dictionary", () => {
        expect(() => read_dictionary_labels(Buffer.from("not a dictionary\n"))).toThrow(/canonical/u);
    });

    it("never names a retired slot", () => {
        const text = DICTIONARY.toString("latin1").replace(
            /slot\.001\.status=active\n(?:slot\.001\.[^\n]*\n)+/u,
            "slot.001.status=retired\nslot.001.name=vehicle_speed\nslot.001.unit=kph\nslot.001.type=f32\n"
        );
        const labels = read_dictionary_labels(Buffer.from(text, "latin1"));
        expect(labels.slots.has(1)).toBe(false);
        expect(labels.slots.size).toBe(7);
    });
});

describe("one watched event", () => {
    const labels = read_dictionary_labels(DICTIONARY);

    it("shows fresh values with their group's age, on the Hub's clock", () => {
        const line = format_event(event(), labels);
        expect(line).toContain("hub t=12.345678 s");
        expect(line).toContain("passive_engine age 3 ms: engine_rpm 3012.50 rpm, throttle_pct 17.25 pct");
    });

    it("shows a stale group as stale, and an invalid signal as no data, never its value", () => {
        const line = format_event(event(), labels);
        expect(line).toContain("passive_vehicle STALE (age 260 ms): vehicle_speed --");
        expect(line).not.toMatch(/vehicle_speed [0-9]/u);
    });

    it("blanks every member of a stale group, even one the event still marks valid (D-084)", () => {
        const line = format_event(event(), labels);
        // A group is one acquisition event: stale for one member is stale for all.
        expect(line).toContain("polled_obd STALE (age 1600 ms): coolant_c --, mil_on --");
        expect(line).not.toMatch(/mil_on [0-9]/u);
    });

    it("blanks a valid member of a group never heard", () => {
        const line = format_event(
            event({
                ages: [{ acquisition_group: 0, age_ms: 65535, stale: false }],
                signals: [{ slot: 0, value: 3012.5, acquisition_group: 0, valid: true }]
            }),
            labels
        );
        expect(line).toContain("passive_engine STALE (never heard): engine_rpm --");
        expect(line).not.toContain("3012");
    });

    it("says when a group has never been heard", () => {
        const line = format_event(
            event({ ages: [{ acquisition_group: 0, age_ms: 65535, stale: true }], signals: [] }),
            labels
        );
        expect(line).toContain("passive_engine STALE (never heard)");
    });

    it("shows nothing from an event under another dictionary", () => {
        const line = format_event(event({ dictionary_sha256: new Uint8Array(32).fill(7) }), labels);
        expect(line).toContain("REFUSED");
        expect(line).not.toContain("3012");
    });
});
