// What the live view shows, from the events the main process sends.

import { describe, expect, it } from "vitest";

import type { ConsoleEvent, LiveGroup, LiveState, LiveTelemetry } from "../ipc/console_ipc";
import { apply_live_event, begin_live, LIVE_SILENCE_FLOOR_MS, live_display, live_silence_limit_ms, NO_DATA, values_expire_at_ms } from "./live_model";
import type { LiveViewState } from "./live_model";

const DICTIONARY = { name: "obduck/sigdict-canonical/v1", sha256_hex: "5a".repeat(32) };

/** The renderer's clock when the test's events arrive. */
const T0 = 10_000;

const state_event = (live_id: string, state: LiveState, message: string | null = null, granted_hz = 10): ConsoleEvent => ({
    type: "live_state",
    live_id,
    state,
    message,
    dictionary: DICTIONARY,
    granted_hz: state === "live" ? granted_hz : null
});

const group = (name: string, index: number, stale: boolean, value: number | null, valid = true, max_age_ms = 2000): LiveGroup => ({
    group_index: index,
    name,
    age_ms: stale ? 1800 : 20,
    max_age_ms,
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

const running = (granted_hz = 10): LiveViewState => {
    const started = { ...begin_live("usb-1", "Hub", granted_hz), live_id: "live-1" };
    const connecting = apply_live_event(started, state_event("live-1", "connecting"), T0);
    return apply_live_event(connecting, state_event("live-1", "live", null, granted_hz), T0);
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
        // A group with no age is never heard, so its value is no data even when it is not marked
        // stale; one whose max age the dictionary does not name can never be aged, so neither.
        const state = apply_live_event(running(), telemetry_event("live-1", {
            groups: [
                group("a", 0, false, 12, false),
                group("b", 1, false, null),
                { ...group("c", 2, false, 4), age_ms: null },
                { ...group("d", 3, false, 5), max_age_ms: null }
            ]
        }), T0);
        expect(values(state)).toEqual([NO_DATA, NO_DATA, NO_DATA, NO_DATA]);
        expect(live_display(state, T0).groups[2]?.freshness).toBe("never heard");
        expect(values_expire_at_ms(state, T0)).toBe(T0 + LIVE_SILENCE_FLOOR_MS);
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

    it("ages every group from the last event, and blanks a group past its max age while a slower one still shows", () => {
        // D-084: a group's max age is its strictest member's. engine_rpm's group allows 200 ms;
        // the event said it was 20 ms old, so 250 ms later it is 270 ms old.
        const state = apply_live_event(running(), telemetry_event("live-1", {
            groups: [group("passive_engine", 0, false, 3000, true, 200), group("polled_obd", 1, false, 91, true, 2000)]
        }), T0);
        expect(values(state, T0 + 180)).toEqual(["3000", "91"]);

        const later = live_display(state, T0 + 250);
        const [engine, polled] = later.groups;
        expect(engine).toMatchObject({ stale: true, freshness: "stale, 270 ms old" });
        expect(engine?.signals[0]).toMatchObject({ value_text: NO_DATA, no_data: true });
        expect(polled).toMatchObject({ stale: false, freshness: "270 ms old" });
        expect(polled?.signals[0]).toMatchObject({ value_text: "91", no_data: false });
        // The window draws again when the 200 ms group goes stale: 180 ms after the event.
        expect(values_expire_at_ms(state, T0)).toBe(T0 + 180);
    });

    it("hides every value after 500 ms with no event, whatever the dictionary allows, and shows the next one", () => {
        expect(LIVE_SILENCE_FLOOR_MS).toBe(500);
        let state = apply_live_event(running(), telemetry_event("live-1", {
            groups: [group("polled_obd", 1, false, 91, true, 5000)]
        }), T0);
        expect(values(state, T0 + 499)).toEqual(["91"]);
        expect(values_expire_at_ms(state, T0)).toBe(T0 + 500);

        const silent = live_display(state, T0 + 501);
        expect(silent.showing_values).toBe(false);
        expect(silent.explanation).toContain("No event for more than 500 ms");
        expect(silent.groups.flatMap((row) => row.signals.map((signal) => signal.value_text))).toEqual([NO_DATA]);

        state = apply_live_event(state, telemetry_event("live-1", { sequence: 2, groups: [group("polled_obd", 1, false, 92, true, 5000)] }), T0 + 900);
        expect(values(state, T0 + 900)).toEqual(["92"]);
    });

    it("scales the silence limit with the granted rate: max(500, 2.5 periods) (D-087)", () => {
        expect(live_silence_limit_ms(50)).toBe(500);
        expect(live_silence_limit_ms(10)).toBe(500);
        expect(live_silence_limit_ms(2)).toBe(1250);
        expect(live_silence_limit_ms(1)).toBe(2500);
        expect(live_silence_limit_ms(null)).toBe(500);

        // At 1 Hz the next event is due a second after the last, so 600 ms of quiet is normal.
        const state = apply_live_event(running(1), telemetry_event("live-1", {
            groups: [group("polled_obd", 1, false, 91, true, 5000)]
        }), T0);
        expect(values(state, T0 + 600)).toEqual(["91"]);
        expect(values(state, T0 + 2500)).toEqual(["91"]);
        expect(values_expire_at_ms(state, T0)).toBe(T0 + 2500);
        const silent = live_display(state, T0 + 2501);
        expect(silent.showing_values).toBe(false);
        expect(silent.explanation).toContain("No event for more than 2500 ms");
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
