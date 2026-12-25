// What the Live tab shows of recordings (D-095), and when its controls may be used.
//
// The MVP Hub has no log storage, so the Console records the log: the operator starts a
// recording on the running live view, may add markers, and stops it. The main process writes
// every event the live view receives, before the window's coalescing, and reports the
// recording's progress about once a second (`recording_state`). This module turns that into
// words and decides which controls are offered; the controller keeps the state and the view
// draws it.
//
// Rules, whatever the view offers:
//
//   - a recording starts only on a live view that is live, of the Hub or a Bridge, with a
//     project open, and only one at a time;
//   - the counts shown are the main process's: events written, the device's drops, the
//     Console's own drops. A drop is never hidden, and a recording that stopped for any reason
//     but the operator says why;
//   - a recording is exported only once it has stopped.
//
// Nothing here touches the DOM, so it is tested without a window.

import type { RecordingExportResponse, RecordingStatus, RecordingStopReason, RecordingSummary } from "../ipc/console_ipc";
import type { Tone } from "./device_view";
import type { LiveViewState } from "./live_model";

export type RecordingRequest = "start" | "stop" | "mark" | "list" | "export";

export interface RecordingPanelState {
    /** The running recording, or the last one this window saw stop, as last reported. */
    current: RecordingStatus | null;
    /** The project's recordings, newest first, as last listed. */
    recordings: RecordingSummary[];
    /** The one recording request in flight. */
    in_flight: RecordingRequest | null;
    /** The last export that completed. */
    last_export: RecordingExportResponse | null;
}

export const MAX_MARKER_LENGTH = 200;

export const initial_recording_state = (): RecordingPanelState => ({
    current: null,
    recordings: [],
    in_flight: null,
    last_export: null
});

export const is_recording = (state: RecordingPanelState): boolean => state.current?.state === "recording";

/**
 * A `recording_state` event or an answer. A report about the recording shown replaces it; a new
 * recording replaces a stopped one; a late report about a recording that is no longer shown is
 * ignored, so a stopped recording's last tick never brings it back.
 */
export const recording_reported = (state: RecordingPanelState, status: RecordingStatus): RecordingPanelState => {
    const current = state.current;
    if (current !== null && current.recording_id !== status.recording_id) {
        if (current.state === "recording" || status.state !== "recording") {
            return state;
        }
    }
    if (current !== null && current.recording_id === status.recording_id && current.state === "stopped" && status.state === "recording") {
        return state;
    }
    return { ...state, current: status };
};

export const STOP_REASON_WORDS: Readonly<Record<RecordingStopReason, string>> = {
    operator: "stopped by the operator",
    storage_error: "stopped: the file could not be written",
    live_view_ended: "stopped: its live view ended",
    project_closed: "stopped: the project was closed",
    console_closed: "stopped: the Console quit",
    source_changed: "stopped: another unit answered on its live view's port"
};

/** `12.3 s`, `4:05`, `1:02:03`. */
export const format_duration = (ms: number): string => {
    if (ms < 60_000) {
        return `${(Math.max(0, ms) / 1000).toFixed(1)} s`;
    }
    const seconds = Math.floor(ms / 1000);
    const hours = Math.floor(seconds / 3600);
    const minutes = Math.floor((seconds % 3600) / 60);
    const rest = String(seconds % 60).padStart(2, "0");
    return hours > 0 ? `${String(hours)}:${String(minutes).padStart(2, "0")}:${rest}` : `${String(minutes)}:${rest}`;
};

export const format_bytes = (bytes: number): string => {
    if (bytes < 1024) {
        return `${String(bytes)} B`;
    }
    if (bytes < 1024 * 1024) {
        return `${(bytes / 1024).toFixed(1)} KiB`;
    }
    return `${(bytes / (1024 * 1024)).toFixed(1)} MiB`;
};

const plural = (count: number, word: string): string => `${String(count)} ${word}${count === 1 ? "" : "s"}`;

export const counts_text = (counts: { events: number; device_dropped: number; console_dropped: number; markers: number }): string =>
    `${plural(counts.events, "event")} · device dropped ${String(counts.device_dropped)} · ` +
    `Console dropped ${String(counts.console_dropped)} · ${plural(counts.markers, "marker")}`;

export interface RecordingRow {
    recording_id: string;
    title: string;
    detail: string;
    /** Why the file cannot be read, in the main process's words. */
    problem: string | null;
    recording_now: boolean;
    can_export: boolean;
    /** Where the last export of this recording went. */
    exported_to: string | null;
}

export interface RecordingDisplay {
    state_label: string;
    tone: Tone;
    explanation: string;
    duration_text: string;
    counts_text: string;
    file_text: string;
    can_start: boolean;
    /** Why Record is not offered, when it is not and no recording is running. */
    start_blocked: string | null;
    can_stop: boolean;
    can_mark: boolean;
    can_refresh: boolean;
    rows: RecordingRow[];
}

export interface RecordingContext {
    project_open: boolean;
    live: LiveViewState | null;
}

const start_blocked_reason = (state: RecordingPanelState, context: RecordingContext): string | null => {
    if (!context.project_open) {
        return "Open a project first.";
    }
    if (is_recording(state)) {
        return "A recording is running. One at a time.";
    }
    const live = context.live;
    if (live === null || live.live_id === null || live.phase !== "live") {
        return "Start a live view of the Hub or a Bridge, and record once it is live.";
    }
    if (state.in_flight !== null) {
        return "Wait for the last request to finish.";
    }
    return null;
};

const row_of = (summary: RecordingSummary, state: RecordingPanelState): RecordingRow => {
    const source = summary.source === null
        ? "unreadable"
        : `${summary.source.role === "hub" ? "Hub" : "Bridge"}${summary.source.record_name === null ? "" : ` ${summary.source.record_name}`}`;
    const started = summary.started_wall_utc ?? summary.recording_id;
    let detail: string;
    if (summary.recording_now) {
        detail = `Recording now · ${format_bytes(summary.bytes)}`;
    } else if (summary.end === null) {
        detail = summary.problem === null
            ? `No end record: cut short before it stopped · ${format_bytes(summary.bytes)}`
            : format_bytes(summary.bytes);
    } else {
        detail = `${format_duration(summary.end.duration_ms)} · ${counts_text(summary.end)} · ` +
            `${STOP_REASON_WORDS[summary.end.reason]} · ${format_bytes(summary.bytes)}`;
    }
    const exported = state.last_export?.recording_id === summary.recording_id ? state.last_export.csv_path : null;
    return {
        recording_id: summary.recording_id,
        title: `${started} · ${source}${summary.project_revision === null ? "" : ` · revision ${String(summary.project_revision)}`}`,
        detail,
        problem: summary.problem,
        recording_now: summary.recording_now,
        can_export: !summary.recording_now && summary.problem === null && state.in_flight === null,
        exported_to: exported
    };
};

export const recording_display = (state: RecordingPanelState, context: RecordingContext): RecordingDisplay => {
    const current = state.current;
    const start_blocked = start_blocked_reason(state, context);
    const running = is_recording(state);
    const rows = context.project_open ? state.recordings.map((summary) => row_of(summary, state)) : [];
    if (current === null) {
        return {
            state_label: "Not recording",
            tone: "neutral",
            explanation: "Record writes every event the live view receives to a file in the project, before the window's coalescing.",
            duration_text: "—",
            counts_text: "—",
            file_text: "—",
            can_start: start_blocked === null,
            start_blocked,
            can_stop: false,
            can_mark: false,
            can_refresh: context.project_open && state.in_flight === null,
            rows
        };
    }
    let state_label: string;
    let tone: Tone;
    let explanation: string;
    if (running) {
        state_label = "Recording";
        tone = "good";
        explanation = "Every event the live view receives is written and flushed to disk at least once a second.";
    } else if (current.stop_reason === "storage_error") {
        state_label = "Stopped";
        tone = "bad";
        explanation = `${STOP_REASON_WORDS.storage_error}. The file keeps what was flushed before.`;
    } else {
        state_label = "Stopped";
        tone = current.stop_reason === "operator" ? "neutral" : "warn";
        explanation = current.stop_reason === null ? "Stopped." : `${STOP_REASON_WORDS[current.stop_reason]}.`;
    }
    if (current.message !== null) {
        explanation = `${explanation} ${current.message}`;
    }
    const source = `${current.source.role === "hub" ? "Hub" : "Bridge"}${current.source.record_name === null ? "" : ` ${current.source.record_name}`}`;
    return {
        state_label,
        tone,
        explanation,
        duration_text: format_duration(current.duration_ms),
        counts_text: counts_text(current),
        file_text: `${current.file_name} · ${source} · ${format_bytes(current.bytes_written)}`,
        can_start: start_blocked === null,
        start_blocked: running ? null : start_blocked,
        can_stop: running && state.in_flight === null,
        can_mark: running && state.in_flight === null,
        can_refresh: context.project_open && state.in_flight === null,
        rows
    };
};
