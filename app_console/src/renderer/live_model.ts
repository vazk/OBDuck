// One live view's state in the renderer, and what it shows.
//
// Values come only from `live_telemetry` events for this view's `live_id`. What the operator
// sees follows invariants 1 and 2 and D-084 (2) without trusting that the main process already
// did:
//
//   - a stale group shows every member as no data, whatever a member's own value says;
//   - a signal that is not valid, or has a null value, is no data;
//   - while the view is not `live` (connecting, reconnecting, stopped, failed) no value is shown,
//     and every `live_state` but an unchanged `live` forgets the last event: a value from before
//     the link went away is not current once the view is live again;
//   - once no event has arrived for `silence_bound_ms` (LIVE_SILENCE_FLOOR_MS, or the
//     dictionary's largest `max_age_ms` when that is longer), no value is shown until the next;
//   - an event that names another dictionary than the view's shows no value.
//
// The dictionary the values are named by is shown with its full hash (invariant 1), beside the
// hash the last event itself named, and backpressure is shown, not hidden: what the device
// coalesced (`dropped_since_last`), what the main process coalesced (`coalesced_in_console`),
// both per event and in total.
//
// Time is the renderer's monotonic clock, passed in, so the rules are tested without one.

import type { ConsoleEvent, LiveState, LiveTelemetry } from "../ipc/console_ipc";
import type { Tone } from "./device_view";

export type LivePhase = "starting" | LiveState;

/**
 * The shortest silence after which no value is shown, ms. The bound is this or the dictionary's
 * largest `max_age_ms`, whichever is longer: a value older than every age the dictionary allows
 * is not current, and a device streaming at all sends more often than this.
 */
export const LIVE_SILENCE_FLOOR_MS = 500;

export interface LiveViewState {
    /** Null until `live_start` answers. */
    live_id: string | null;
    device_handle: string;
    device_label: string;
    requested_hz: number;
    phase: LivePhase;
    message: string | null;
    dictionary: { name: string; sha256_hex: string } | null;
    /** The dictionary's largest `max_age_ms`, from the last `live_state`; 0 before one. */
    largest_max_age_ms: number;
    granted_hz: number | null;
    /** The last event since the view last went live, or null. */
    telemetry: LiveTelemetry | null;
    /** When `telemetry` arrived, on the renderer's clock. */
    telemetry_at_ms: number | null;
    events_received: number;
    device_dropped_total: number;
    console_coalesced_total: number;
    /** Times the link went away and the main process began reconnecting. */
    reconnects: number;
}

export const NO_DATA = "no data";

export const begin_live = (device_handle: string, device_label: string, requested_hz: number): LiveViewState => ({
    live_id: null,
    device_handle,
    device_label,
    requested_hz,
    phase: "starting",
    message: null,
    dictionary: null,
    largest_max_age_ms: 0,
    granted_hz: null,
    telemetry: null,
    telemetry_at_ms: null,
    events_received: 0,
    device_dropped_total: 0,
    console_coalesced_total: 0,
    reconnects: 0
});

/** How long the view may go without an event before it shows no value, ms. */
export const silence_bound_ms = (state: LiveViewState): number => Math.max(LIVE_SILENCE_FLOOR_MS, state.largest_max_age_ms);

/**
 * Applies one event that arrived at `now_ms`; an event for another live view leaves the state as
 * it was.
 */
export const apply_live_event = (state: LiveViewState, event: ConsoleEvent, now_ms: number): LiveViewState => {
    if (event.type === "provision_progress" || state.live_id === null || event.live_id !== state.live_id) {
        return state;
    }
    if (event.type === "live_state") {
        const unchanged_live = state.phase === "live" && event.state === "live" &&
            state.dictionary?.sha256_hex === event.dictionary.sha256_hex;
        return {
            ...state,
            phase: event.state,
            message: event.message,
            dictionary: event.dictionary,
            largest_max_age_ms: event.largest_max_age_ms,
            granted_hz: event.granted_hz,
            telemetry: unchanged_live ? state.telemetry : null,
            telemetry_at_ms: unchanged_live ? state.telemetry_at_ms : null,
            reconnects: state.reconnects + (event.state === "reconnecting" && state.phase !== "reconnecting" ? 1 : 0)
        };
    }
    const telemetry = event.telemetry;
    return {
        ...state,
        telemetry,
        telemetry_at_ms: now_ms,
        events_received: state.events_received + 1,
        device_dropped_total: state.device_dropped_total + telemetry.dropped_since_last,
        console_coalesced_total: state.console_coalesced_total + telemetry.coalesced_in_console
    };
};

export const is_live_active = (state: LiveViewState | null): boolean =>
    state !== null && state.phase !== "stopped" && state.phase !== "failed";

/**
 * When the values now shown stop being shown for silence, on the renderer's clock, or null when
 * none are shown. The window draws again then.
 */
export const values_expire_at_ms = (state: LiveViewState, now_ms: number): number | null => {
    if (!live_display(state, now_ms).showing_values || state.telemetry_at_ms === null) {
        return null;
    }
    return state.telemetry_at_ms + silence_bound_ms(state);
};

// --- what is shown -----------------------------------------------------------------------------

export interface LiveSignalRow {
    slot: number;
    name: string;
    unit: string;
    /** The value as text, or "no data". */
    value_text: string;
    no_data: boolean;
}

export interface LiveGroupRow {
    name: string;
    stale: boolean;
    freshness: string;
    signals: LiveSignalRow[];
}

export interface LiveDisplay {
    phase_label: string;
    phase_tone: Tone;
    explanation: string;
    dictionary_text: string;
    /** The hash the last event itself named, and whether it is the view's. */
    event_dictionary_text: string;
    rate_text: string;
    backpressure_text: string;
    /** Whether values may be shown at all: only while live, under the view's dictionary, and
     * within the silence bound of the last event. */
    showing_values: boolean;
    groups: LiveGroupRow[];
}

const PHASES: Readonly<Record<LivePhase, { label: string; tone: Tone; explanation: string }>> = {
    starting: { label: "Starting", tone: "neutral", explanation: "Asking the main process to open the device." },
    connecting: { label: "Connecting", tone: "neutral", explanation: "Opening the device and subscribing." },
    live: { label: "Live", tone: "good", explanation: "Subscribed. Values are the device's latest; missed events are not replayed." },
    reconnecting: {
        label: "Reconnecting",
        tone: "warn",
        explanation: "The link went away. The Console keeps trying until you stop; values are hidden until it is back."
    },
    stopped: { label: "Stopped", tone: "neutral", explanation: "The live view is stopped." },
    failed: { label: "Failed", tone: "bad", explanation: "The live view gave up for a reason a retry cannot fix." }
};

export const format_value = (value: number): string => {
    if (Number.isInteger(value)) {
        return String(value);
    }
    return String(Math.round(value * 1000) / 1000);
};

const freshness_of = (age_ms: number | null, stale: boolean): string => {
    if (age_ms === null) {
        return "never heard";
    }
    return `${stale ? "stale, " : ""}${String(age_ms)} ms old`;
};

export const live_display = (state: LiveViewState, now_ms: number): LiveDisplay => {
    const phase = PHASES[state.phase];
    const telemetry = state.telemetry;
    const dictionary = state.dictionary;
    const bound = silence_bound_ms(state);
    const proven = telemetry !== null && dictionary !== null && telemetry.dictionary_sha256_hex === dictionary.sha256_hex;
    const silent = state.telemetry_at_ms === null || now_ms - state.telemetry_at_ms > bound;
    const showing_values = state.phase === "live" && proven && !silent;
    const groups: LiveGroupRow[] = (telemetry?.groups ?? []).map((group) => ({
        name: group.name,
        stale: group.stale,
        freshness: freshness_of(group.age_ms, group.stale),
        signals: group.signals.map((signal) => {
            const shown = showing_values && !group.stale && signal.valid && signal.value !== null;
            return {
                slot: signal.slot,
                name: signal.name,
                unit: signal.unit,
                value_text: shown && signal.value !== null ? format_value(signal.value) : NO_DATA,
                no_data: !shown
            };
        })
    }));

    let explanation = state.message === null ? phase.explanation : `${phase.explanation} ${state.message}`;
    if (state.phase === "live" && telemetry !== null && proven && silent) {
        explanation = `${explanation} No event for more than ${String(bound)} ms: values are hidden until the next one.`;
    }

    let event_dictionary_text: string;
    if (telemetry === null) {
        event_dictionary_text = "No event has named the device's dictionary yet.";
    } else if (proven) {
        event_dictionary_text = `The last event named sha256 ${telemetry.dictionary_sha256_hex}, the project's.`;
    } else {
        event_dictionary_text = `The last event named sha256 ${telemetry.dictionary_sha256_hex}, not the project's: its values are not shown.`;
    }

    const rate = state.granted_hz === null
        ? `Requested ${String(state.requested_hz)} Hz`
        : `Requested ${String(state.requested_hz)} Hz, granted ${String(state.granted_hz)} Hz`;
    const backpressure = telemetry === null
        ? "No events yet."
        : `Event ${String(telemetry.sequence)} · device dropped ${String(telemetry.dropped_since_last)} since the last ` +
            `(${String(state.device_dropped_total)} in all) · Console coalesced ${String(telemetry.coalesced_in_console)} ` +
            `(${String(state.console_coalesced_total)} in all) · ${String(state.events_received)} shown`;
    return {
        phase_label: phase.label + (state.reconnects > 0 ? ` · ${String(state.reconnects)} reconnect${state.reconnects === 1 ? "" : "s"}` : ""),
        phase_tone: phase.tone,
        explanation,
        dictionary_text: dictionary === null ? "Dictionary not yet named by the device" : `${dictionary.name} · sha256 ${dictionary.sha256_hex}`,
        event_dictionary_text,
        rate_text: rate,
        backpressure_text: backpressure,
        showing_values,
        groups
    };
};
