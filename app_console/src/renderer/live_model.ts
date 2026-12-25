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
//   - every group ages on the renderer's clock from the last event: its age is the event's
//     `age_ms` plus the time since the event arrived, and past the group's max age (its
//     strictest member's `max_age_ms`, D-084 (2)) it shows no data until a fresher event;
//   - a group with no age (never heard), or whose max age the dictionary does not name, shows
//     no data: it cannot be aged, so it is never shown as current;
//   - once no event has arrived for longer than the silence limit, max(LIVE_SILENCE_FLOOR_MS,
//     2.5 periods of the granted rate) (D-087), no value is shown at all, whatever the
//     dictionary allows: the firmware's Hub-silence rule (`rt_receiver`), widened so a slow
//     subscription's normal gap between events is not taken for silence;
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

/** The silence limit's floor, ms: the Gauge's 500 ms Hub-silence rule. */
export const LIVE_SILENCE_FLOOR_MS = 500;

/** Event periods the silence limit allows at the granted rate (D-087). */
const LIVE_SILENCE_PERIODS = 2.5;

/** After this long with no event, ms, no value is shown: max(500, 2.5 × 1000 / granted Hz) (D-087). */
export const live_silence_limit_ms = (granted_hz: number | null): number =>
    granted_hz === null || granted_hz <= 0
        ? LIVE_SILENCE_FLOOR_MS
        : Math.max(LIVE_SILENCE_FLOOR_MS, (LIVE_SILENCE_PERIODS * 1000) / granted_hz);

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
    granted_hz: null,
    telemetry: null,
    telemetry_at_ms: null,
    events_received: 0,
    device_dropped_total: 0,
    console_coalesced_total: 0,
    reconnects: 0
});

/**
 * Applies one event that arrived at `now_ms`; an event for another live view leaves the state as
 * it was.
 */
export const apply_live_event = (state: LiveViewState, event: ConsoleEvent, now_ms: number): LiveViewState => {
    if (event.type === "provision_progress" || event.type === "recording_state" || event.type === "display_install_progress" ||
        state.live_id === null || event.live_id !== state.live_id) {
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

/** A group's age now: the event's `age_ms` plus the time since the event arrived. */
const age_now_ms = (age_ms: number | null, arrived_at_ms: number, now_ms: number): number | null =>
    age_ms === null ? null : age_ms + Math.max(0, now_ms - arrived_at_ms);

/**
 * The next moment something now shown stops being shown, on the renderer's clock: a group passing
 * its max age, or the silence limit, whichever is first. Null when nothing is shown. The window
 * draws again then; a value is hidden once its bound is exceeded, as the firmware compares.
 */
export const values_expire_at_ms = (state: LiveViewState, now_ms: number): number | null => {
    const arrived_at = state.telemetry_at_ms;
    if (!live_display(state, now_ms).showing_values || arrived_at === null || state.telemetry === null) {
        return null;
    }
    let first = arrived_at + live_silence_limit_ms(state.granted_hz);
    for (const group of state.telemetry.groups) {
        const age = age_now_ms(group.age_ms, arrived_at, now_ms);
        if (group.stale || age === null || group.max_age_ms === null || age > group.max_age_ms) {
            continue;
        }
        first = Math.min(first, arrived_at + group.max_age_ms - (group.age_ms ?? 0));
    }
    return first;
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
     * within the silence limit of the last event. Each group is also judged by its own age. */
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
    const proven = telemetry !== null && dictionary !== null && telemetry.dictionary_sha256_hex === dictionary.sha256_hex;
    const arrived_at = state.telemetry_at_ms;
    const silence_limit_ms = live_silence_limit_ms(state.granted_hz);
    const silent = arrived_at === null || now_ms - arrived_at > silence_limit_ms;
    const showing_values = state.phase === "live" && proven && !silent;
    const groups: LiveGroupRow[] = (telemetry?.groups ?? []).map((group) => {
        // D-084 (2): the device's `stale`, or older now than the group's strictest member allows.
        const age = arrived_at === null ? group.age_ms : age_now_ms(group.age_ms, arrived_at, now_ms);
        const stale = group.stale || (age !== null && group.max_age_ms !== null && age > group.max_age_ms);
        // No age, or no max age to judge one by: never shown as current.
        const ageable = age !== null && group.max_age_ms !== null;
        return {
            name: group.name,
            stale,
            freshness: freshness_of(age, stale),
            signals: group.signals.map((signal) => {
                const shown = showing_values && ageable && !stale && signal.valid && signal.value !== null;
                return {
                    slot: signal.slot,
                    name: signal.name,
                    unit: signal.unit,
                    value_text: shown && signal.value !== null ? format_value(signal.value) : NO_DATA,
                    no_data: !shown
                };
            })
        };
    });

    let explanation = state.message === null ? phase.explanation : `${phase.explanation} ${state.message}`;
    if (state.phase === "live" && telemetry !== null && proven && silent) {
        explanation = `${explanation} No event for more than ${String(silence_limit_ms)} ms: values are hidden until the next one.`;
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
