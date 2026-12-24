// What the live view shows, from the events the main process sends.

import { describe, expect, it } from "vitest";

import type { ConsoleEvent, LiveGroup, LiveState, LiveTelemetry } from "../ipc/console_ipc";
import { apply_live_event, begin_live, LIVE_SILENCE_FLOOR_MS, live_display, NO_DATA, silence_bound_ms } from "./live_model";
import type { LiveViewState } from "./live_model";

const DICTIONARY = { name: "obduck/sigdict-canonical/v1", sha256_hex: "5a".repeat(32) };

/** The renderer's clock when the test's events arrive. */
const T0 = 10_000;

const state_event = (live_id: string, state: LiveState, message: string | null = null, largest_max_age_ms = 200): ConsoleEvent => ({
    type: "live_state",
    live_id,
    state,
    message,
    dictionary: DICTIONARY,
    largest_max_age_ms,
    granted_hz: state === "live" ? 10 : null
});

const group = (name: string, index: number, stale: boolean, value: number | null, valid = true): LiveGroup => ({
    group_index: index,
    name,
    age_ms: stale ? 1800 : 20,
    stale,
    signals: [{ slot: index, name: `${name}_signal`, unit: "rpm", valid, value }]
});

const telemetry_event = (live_id: string, telemetry: Partial<LiveTelemetry>): ConsoleEvent => ({
    type: "live_telemetry",
    live_id,
    telemetry: {
        dictionary_sha256_hex: DICTIONARY.sha256_hex,
        monotonic_us: 1000,
        sequence: 1,
        dropped_since_last: 0,
        coalesced_in_console: 0,
        groups: [],
        ...telemetry
    }
});

const running = (largest_max_age_ms = 200): LiveViewState => {
    const started = { ...begin_live("usb-1", "Hub", 10), live_id: "live-1" };
    const connecting = apply_live_event(started, state_event("live-1", "connecting", null, largest_max_age_ms), T0);
    return apply_live_event(connecting, state_event("live-1", "live", null, largest_max_age_ms), T0);
};

const values = (state: LiveViewState, now_ms = T0): string[] =>
    live_display(state, now_ms).groups.flatMap((row) => row.signals.map((signal) => signal.value_text));

describe("live values", () => {
    it("shows a stale group's members as no data, even when the event carries a value", () => {
        // The main process blanks a stale group (D-084 (2)); the view does not rely on it.
        const state = apply_live_event(running(), telemetry_event("live-1", {
            groups: [group("fast_can", 0, false, 3250.5), group("polled_obd", 1, true, 91)]
        }), T0);
        const [fresh, stale] = live_display(state, T0).groups;
        expect(fresh?.signals[0]).toMatchObject({ value_text: "3250.5", no_data: false });
        expect(stale).toMatchObject({ stale: true, freshness: "stale, 1800 ms old" });
        expect(stale?.signals[0]).toMatchObject({ value_text: NO_DATA, no_data: true, unit: "rpm" });
    });

    it("shows an invalid or null signal as no data, and a group never heard as such", () => {
        const state = apply_live_event(running(), telemetry_event("live-1", {
            groups: [group("a", 0, false, 12, false), group("b", 1, false, null), { ...group("c", 2, false, 4), age_ms: null }]
        }), T0);
        expect(values(state)).toEqual([NO_DATA, NO_DATA, "4"]);
        expect(live_display(state, T0).groups[2]?.freshness).toBe("never heard");
    });

    it("forgets the last values across a reconnect: once live again, nothing shows until a new event", () => {
        let state = apply_live_event(running(), telemetry_event("live-1", { groups: [group("fast_can", 0, false, 3000)] }), T0);
        expect(values(state)).toEqual(["3000"]);

        state = apply_live_event(state, state_event("live-1", "reconnecting", "the link went away"), T0 + 10);
        const display = live_display(state, T0 + 10);
        expect(display).toMatchObject({ phase_label: "Reconnecting · 1 reconnect", phase_tone: "warn", showing_values: false });
        expect(display.explanation).toContain("the link went away");
        expect(values(state, T0 + 10)).toEqual([]);

        // Invariant 2: the value from before the link went away is not current, live or not.
        state = apply_live_event(state, state_event("live-1", "live"), T0 + 20);
        expect(live_display(state, T0 + 20)).toMatchObject({ showing_values: false, backpressure_text: "No events yet." });
        expect(values(state, T0 + 20)).toEqual([]);

        state = apply_live_event(state, telemetry_event("live-1", { sequence: 2, groups: [group("fast_can", 0, false, 3100)] }), T0 + 30);
        expect(values(state, T0 + 30)).toEqual(["3100"]);

        state = apply_live_event(state, state_event("live-1", "failed", "the device holds another dictionary"), T0 + 40);
        expect(live_display(state, T0 + 40)).toMatchObject({ phase_label: "Failed · 1 reconnect", phase_tone: "bad", showing_values: false });
        expect(values(state, T0 + 40)).toEqual([]);
    });

    it("keeps the values across an unchanged live state", () => {
        let state = apply_live_event(running(), telemetry_event("live-1", { groups: [group("fast_can", 0, false, 3000)] }), T0);
        state = apply_live_event(state, state_event("live-1", "live"), T0 + 5);
        expect(values(state, T0 + 5)).toEqual(["3000"]);
    });

    it("hides every value once no event has come within the silence bound, and shows the next one", () => {
        expect(LIVE_SILENCE_FLOOR_MS).toBe(500);
        let state = apply_live_event(running(), telemetry_event("live-1", { groups: [group("fast_can", 0, false, 3000)] }), T0);
        expect(silence_bound_ms(state)).toBe(500);
        expect(values(state, T0 + 500)).toEqual(["3000"]);

        const silent = live_display(state, T0 + 501);
        expect(silent.showing_values).toBe(false);
        expect(silent.explanation).toContain("No event for more than 500 ms");
        expect(silent.groups.flatMap((row) => row.signals.map((signal) => signal.value_text))).toEqual([NO_DATA]);

        state = apply_live_event(state, telemetry_event("live-1", { sequence: 2, groups: [group("fast_can", 0, false, 3050)] }), T0 + 900);
        expect(values(state, T0 + 900)).toEqual(["3050"]);
    });

    it("waits for the dictionary's largest max_age_ms when that is longer than the floor", () => {
        const state = apply_live_event(running(5000), telemetry_event("live-1", { groups: [group("polled_obd", 2, false, 91)] }), T0);
        expect(silence_bound_ms(state)).toBe(5000);
        expect(values(state, T0 + 4999)).toEqual(["91"]);
        expect(values(state, T0 + 5001)).toEqual([NO_DATA]);
    });
});

describe("dictionary identity and backpressure", () => {
    it("names the dictionary by its full hash and shows what the device and the Console coalesced", () => {
        let state = apply_live_event(running(), telemetry_event("live-1", { sequence: 7, dropped_since_last: 4, coalesced_in_console: 2 }), T0);
        state = apply_live_event(state, telemetry_event("live-1", { sequence: 9, dropped_since_last: 1, coalesced_in_console: 0 }), T0);
        const display = live_display(state, T0);
        expect(display.dictionary_text).toBe(`obduck/sigdict-canonical/v1 · sha256 ${"5a".repeat(32)}`);
        expect(display.rate_text).toBe("Requested 10 Hz, granted 10 Hz");
        expect(display.backpressure_text).toBe(
            "Event 9 · device dropped 1 since the last (5 in all) · Console coalesced 0 (2 in all) · 2 shown"
        );
    });

    it("shows the hash the last event proved, and no value from an event under another", () => {
        let state = running();
        expect(live_display(state, T0).event_dictionary_text).toBe("No event has named the device's dictionary yet.");
        state = apply_live_event(state, telemetry_event("live-1", { groups: [group("fast_can", 0, false, 3000)] }), T0);
        expect(live_display(state, T0).event_dictionary_text).toBe(`The last event named sha256 ${"5a".repeat(32)}, the project's.`);

        state = apply_live_event(state, telemetry_event("live-1", { dictionary_sha256_hex: "ab".repeat(32), groups: [group("fast_can", 0, false, 3100)] }), T0 + 5);
        const display = live_display(state, T0 + 5);
        expect(display.showing_values).toBe(false);
        expect(display.event_dictionary_text).toBe(`The last event named sha256 ${"ab".repeat(32)}, not the project's: its values are not shown.`);
        expect(values(state, T0 + 5)).toEqual([NO_DATA]);
    });

    it("ignores events for another live view and before its ID is known", () => {
        const state = running();
        expect(apply_live_event(state, telemetry_event("live-2", { groups: [group("x", 0, false, 1)] }), T0)).toBe(state);
        expect(apply_live_event(state, state_event("live-2", "failed"), T0)).toBe(state);
        const unnamed = begin_live("usb-1", "Hub", 10);
        expect(apply_live_event(unnamed, state_event("live-1", "live"), T0)).toBe(unnamed);
    });
});
