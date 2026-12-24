// What the live view shows, from the events the main process sends.

import { describe, expect, it } from "vitest";

import type { ConsoleEvent, LiveGroup, LiveState, LiveTelemetry } from "../ipc/console_ipc";
import { apply_live_event, begin_live, live_display, NO_DATA } from "./live_model";
import type { LiveViewState } from "./live_model";

const DICTIONARY = { name: "obduck/sigdict-canonical/v1", sha256_hex: "5a".repeat(32) };

const state_event = (live_id: string, state: LiveState, message: string | null = null): ConsoleEvent => ({
    type: "live_state",
    live_id,
    state,
    message,
    dictionary: DICTIONARY,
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
    telemetry: { monotonic_us: 1000, sequence: 1, dropped_since_last: 0, coalesced_in_console: 0, groups: [], ...telemetry }
});

const running = (): LiveViewState => {
    const started = { ...begin_live("usb-1", "Hub", 10), live_id: "live-1" };
    return apply_live_event(apply_live_event(started, state_event("live-1", "connecting")), state_event("live-1", "live"));
};

const values = (state: LiveViewState): string[] =>
    live_display(state).groups.flatMap((row) => row.signals.map((signal) => signal.value_text));

describe("live values", () => {
    it("shows a stale group's members as no data, even when the event carries a value", () => {
        // The main process blanks a stale group (D-084 (2)); the view does not rely on it.
        const state = apply_live_event(running(), telemetry_event("live-1", {
            groups: [group("fast_can", 0, false, 3250.5), group("polled_obd", 1, true, 91)]
        }));
        const [fresh, stale] = live_display(state).groups;
        expect(fresh?.signals[0]).toMatchObject({ value_text: "3250.5", no_data: false });
        expect(stale).toMatchObject({ stale: true, freshness: "stale, 1800 ms old" });
        expect(stale?.signals[0]).toMatchObject({ value_text: NO_DATA, no_data: true, unit: "rpm" });
    });

    it("shows an invalid or null signal as no data, and a group never heard as such", () => {
        const state = apply_live_event(running(), telemetry_event("live-1", {
            groups: [group("a", 0, false, 12, false), group("b", 1, false, null), { ...group("c", 2, false, 4), age_ms: null }]
        }));
        expect(values(state)).toEqual([NO_DATA, NO_DATA, "4"]);
        expect(live_display(state).groups[2]?.freshness).toBe("never heard");
    });

    it("hides every value while reconnecting, counts the reconnect, and shows values again once live", () => {
        let state = apply_live_event(running(), telemetry_event("live-1", { groups: [group("fast_can", 0, false, 3000)] }));
        expect(values(state)).toEqual(["3000"]);

        state = apply_live_event(state, state_event("live-1", "reconnecting", "the link went away"));
        const display = live_display(state);
        expect(display).toMatchObject({ phase_label: "Reconnecting · 1 reconnect", phase_tone: "warn", showing_values: false });
        expect(display.explanation).toContain("the link went away");
        expect(values(state)).toEqual([NO_DATA]);

        state = apply_live_event(state, state_event("live-1", "live"));
        expect(values(state)).toEqual(["3000"]);
        state = apply_live_event(state, state_event("live-1", "failed", "the device holds another dictionary"));
        expect(live_display(state)).toMatchObject({ phase_label: "Failed · 1 reconnect", phase_tone: "bad" });
        expect(values(state)).toEqual([NO_DATA]);
    });
});

describe("dictionary identity and backpressure", () => {
    it("names the dictionary by its full hash and shows what the device and the Console coalesced", () => {
        let state = apply_live_event(running(), telemetry_event("live-1", { sequence: 7, dropped_since_last: 4, coalesced_in_console: 2 }));
        state = apply_live_event(state, telemetry_event("live-1", { sequence: 9, dropped_since_last: 1, coalesced_in_console: 0 }));
        const display = live_display(state);
        expect(display.dictionary_text).toBe(`obduck/sigdict-canonical/v1 · sha256 ${"5a".repeat(32)}`);
        expect(display.rate_text).toBe("Requested 10 Hz, granted 10 Hz");
        expect(display.backpressure_text).toBe(
            "Event 9 · device dropped 1 since the last (5 in all) · Console coalesced 0 (2 in all) · 2 shown"
        );
    });

    it("ignores events for another live view and before its ID is known", () => {
        const state = running();
        expect(apply_live_event(state, telemetry_event("live-2", { groups: [group("x", 0, false, 1)] }))).toBe(state);
        expect(apply_live_event(state, state_event("live-2", "failed"))).toBe(state);
        const unnamed = begin_live("usb-1", "Hub", 10);
        expect(apply_live_event(unnamed, state_event("live-1", "live"))).toBe(unnamed);
    });
});
