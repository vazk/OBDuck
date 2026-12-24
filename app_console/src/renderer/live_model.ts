// One live view's state in the renderer, and what it shows.
//
// Values come only from `live_telemetry` events for this view's `live_id`. What the operator
// sees follows invariant 2 and D-084 (2) without trusting that the main process already did:
//
//   - a stale group shows every member as no data, whatever a member's own value says;
//   - a signal that is not valid, or has a null value, is no data;
//   - while the view is not `live` (connecting, reconnecting, stopped, failed) no value is shown,
//     because the last one is from before the link went away and would read as current.
//
// The dictionary the values are named by is shown with its full hash (invariant 1), and
// backpressure is shown, not hidden: what the device coalesced (`dropped_since_last`), what the
// main process coalesced (`coalesced_in_console`), both per event and in total.

import type { ConsoleEvent, LiveState, LiveTelemetry } from "../ipc/console_ipc";
import type { Tone } from "./device_view";

export type LivePhase = "starting" | LiveState;

export interface LiveViewState {
    /** Null until `live_start` answers. */
    live_id: string | null;
    device_handle: string;
    device_label: string;
    requested_hz: number;
    phase: LivePhase;
    message: string | null;
    dictionary: { name: string; sha256_hex: string } | null;
    granted_hz: number | null;
    telemetry: LiveTelemetry | null;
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
    granted_hz: null,
    telemetry: null,
    events_received: 0,
    device_dropped_total: 0,
    console_coalesced_total: 0,
    reconnects: 0
});

/** Applies one event; an event for another live view leaves the state as it was. */
export const apply_live_event = (state: LiveViewState, event: ConsoleEvent): LiveViewState => {
    if (event.type === "provision_progress" || state.live_id === null || event.live_id !== state.live_id) {
        return state;
    }
    if (event.type === "live_state") {
        return {
            ...state,
            phase: event.state,
            message: event.message,
            dictionary: event.dictionary,
            granted_hz: event.granted_hz,
            reconnects: state.reconnects + (event.state === "reconnecting" && state.phase !== "reconnecting" ? 1 : 0)
        };
    }
    const telemetry = event.telemetry;
    return {
        ...state,
        telemetry,
        events_received: state.events_received + 1,
        device_dropped_total: state.device_dropped_total + telemetry.dropped_since_last,
        console_coalesced_total: state.console_coalesced_total + telemetry.coalesced_in_console
    };
};

export const is_live_active = (state: LiveViewState | null): boolean =>
    state !== null && state.phase !== "stopped" && state.phase !== "failed";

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
    rate_text: string;
    backpressure_text: string;
    /** Whether values may be shown at all: only while live. */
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

export const live_display = (state: LiveViewState): LiveDisplay => {
    const phase = PHASES[state.phase];
    const showing_values = state.phase === "live";
    const telemetry = state.telemetry;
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

    const dictionary = state.dictionary;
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
        explanation: state.message === null ? phase.explanation : `${phase.explanation} ${state.message}`,
        dictionary_text: dictionary === null ? "Dictionary not yet named by the device" : `${dictionary.name} · sha256 ${dictionary.sha256_hex}`,
        rate_text: rate,
        backpressure_text: backpressure,
        showing_values,
        groups
    };
};
