// What the Live tab shows of recordings, and when its controls are offered (D-095).

import { describe, expect, it } from "vitest";

import type { RecordingStatus, RecordingSummary } from "../ipc/console_ipc";
import { begin_live } from "./live_model";
import type { LiveViewState } from "./live_model";
import { format_duration, initial_recording_state, recording_display, recording_reported } from "./recording_model";
import type { RecordingPanelState } from "./recording_model";

const status = (change: Partial<RecordingStatus> = {}): RecordingStatus => ({
    recording_id: "20261224T153012Z-a1b2c3",
    live_id: "live-1",
    file_name: "20261224T153012Z-a1b2c3.obrec",
    source: { role: "bridge", device_id_hex: "44".repeat(16), record_name: "bridge-1" },
    state: "recording",
    started_wall_utc: "2026-12-24T15:30:12.000Z",
    duration_ms: 65_400,
    events: 1308,
    device_dropped: 3,
    console_dropped: 0,
    markers: 2,
    bytes_written: 2_400_000,
    stop_reason: null,
    message: null,
    ...change
});

const summary = (change: Partial<RecordingSummary> = {}): RecordingSummary => ({
    recording_id: "20261224T150000Z-000001",
    file_name: "20261224T150000Z-000001.obrec",
    bytes: 2048,
    recording_now: false,
    problem: null,
    started_wall_utc: "2026-12-24T15:00:00.000Z",
    source: { role: "hub", device_id_hex: "22".repeat(16), record_name: "hub" },
    project_revision: 4,
    dictionary: { name: "obduck_mvp", sha256_hex: "dd".repeat(32) },
    granted_hz: 20,
    end: { reason: "operator", duration_ms: 12_300, events: 246, device_dropped: 0, console_dropped: 1, markers: 0 },
    ...change
});

const live_view = (phase: LiveViewState["phase"]): LiveViewState => ({ ...begin_live("usb-1", "Bridge bridge-1", 20), live_id: "live-1", phase });

const with_current = (current: RecordingStatus | null, change: Partial<RecordingPanelState> = {}): RecordingPanelState =>
    ({ ...initial_recording_state(), current, ...change });

describe("starting a recording", () => {
    it("is offered only on a live view that is live, with a project open, and nothing else running", () => {
        const idle = initial_recording_state();
        expect(recording_display(idle, { project_open: false, live: live_view("live") })).toMatchObject({
            can_start: false, start_blocked: "Open a project first."
        });
        for (const phase of ["starting", "connecting", "reconnecting", "stopped", "failed"] as const) {
            expect(recording_display(idle, { project_open: true, live: live_view(phase) }).can_start, phase).toBe(false);
        }
        expect(recording_display(idle, { project_open: true, live: null }).start_blocked).toMatch(/Start a live view/u);
        const offered = recording_display(idle, { project_open: true, live: live_view("live") });
        expect(offered).toMatchObject({ can_start: true, start_blocked: null, can_stop: false, can_mark: false, state_label: "Not recording" });

        const running = recording_display(with_current(status()), { project_open: true, live: live_view("live") });
        expect(running).toMatchObject({ can_start: false, can_stop: true, can_mark: true, state_label: "Recording", tone: "good" });
        const busy = recording_display({ ...initial_recording_state(), in_flight: "start" }, { project_open: true, live: live_view("live") });
        expect(busy.can_start).toBe(false);
    });
});

describe("a running or stopped recording", () => {
    it("shows its duration, every count including both drops, and its file", () => {
        const display = recording_display(with_current(status()), { project_open: true, live: live_view("live") });
        expect(display.duration_text).toBe("1:05");
        expect(display.counts_text).toBe("1308 events · device dropped 3 · Console dropped 0 · 2 markers");
        expect(display.file_text).toBe("20261224T153012Z-a1b2c3.obrec · Bridge bridge-1 · 2.3 MiB");
        expect(display.explanation).toMatch(/flushed to disk at least once a second/u);
    });

    it("says why it stopped, and a storage error is a failure", () => {
        const operator = recording_display(with_current(status({ state: "stopped", stop_reason: "operator" })), { project_open: true, live: live_view("live") });
        expect(operator).toMatchObject({ state_label: "Stopped", tone: "neutral", can_stop: false, can_mark: false, can_start: true });
        const storage = recording_display(
            with_current(status({ state: "stopped", stop_reason: "storage_error", message: "the recording could not be written: ENOSPC" })),
            { project_open: true, live: live_view("live") }
        );
        expect(storage.tone).toBe("bad");
        expect(storage.explanation).toContain("the file could not be written");
        expect(storage.explanation).toContain("ENOSPC");
        const ended = recording_display(with_current(status({ state: "stopped", stop_reason: "live_view_ended" })), { project_open: true, live: live_view("stopped") });
        expect(ended).toMatchObject({ tone: "warn", explanation: "stopped: its live view ended." });
    });

    it("never lets a late report bring back a recording that stopped, or replace a running one", () => {
        const running = with_current(status({ events: 10 }));
        const ticked = recording_reported(running, status({ events: 20 }));
        expect(ticked.current?.events).toBe(20);
        const stopped = recording_reported(ticked, status({ state: "stopped", stop_reason: "operator", events: 21 }));
        expect(stopped.current?.state).toBe("stopped");
        // The last tick, sent before the stop, arrives after it.
        expect(recording_reported(stopped, status({ events: 20 }))).toBe(stopped);
        // Another recording's report does not replace the running one.
        expect(recording_reported(ticked, status({ recording_id: "20261224T160000Z-ffffff" }))).toBe(ticked);
        // A new recording replaces a stopped one.
        const next = recording_reported(stopped, status({ recording_id: "20261224T160000Z-ffffff", events: 0 }));
        expect(next.current?.recording_id).toBe("20261224T160000Z-ffffff");
    });
});

describe("the list of recordings", () => {
    it("summarises each from its header and end record, and exports only a stopped, readable one", () => {
        const state = with_current(null, {
            recordings: [
                summary({ recording_id: "20261224T160000Z-000003", recording_now: true, end: null }),
                summary({ recording_id: "20261224T155000Z-000002", end: null }),
                summary(),
                summary({ recording_id: "20261224T140000Z-000000", problem: "the recording's dictionary text hashes to ab…", source: null, end: null, started_wall_utc: null, project_revision: null })
            ],
            last_export: { recording_id: "20261224T150000Z-000001", csv_path: "/p/recordings/20261224T150000Z-000001.csv", rows: 247, columns: 30, torn_tail: false, ended: true, corrupt_lines: 0 }
        });
        const rows = recording_display(state, { project_open: true, live: null }).rows;
        expect(rows.map((row) => row.can_export)).toEqual([false, true, true, false]);
        expect(rows[0]?.detail).toMatch(/^Recording now/u);
        expect(rows[1]?.detail).toMatch(/No end record: cut short/u);
        expect(rows[2]).toMatchObject({
            title: "2026-12-24T15:00:00.000Z · Hub hub · revision 4",
            detail: "12.3 s · 246 events · device dropped 0 · Console dropped 1 · 0 markers · stopped by the operator · 2.0 KiB",
            exported_to: "/p/recordings/20261224T150000Z-000001.csv"
        });
        expect(rows[3]?.problem).toMatch(/hashes to/u);
        expect(rows[3]?.title).toMatch(/^20261224T140000Z-000000 · unreadable/u);
        expect(recording_display(state, { project_open: false, live: null }).rows).toEqual([]);
        expect(recording_display({ ...state, in_flight: "export" }, { project_open: true, live: null }).rows.some((row) => row.can_export)).toBe(false);
    });

    it("writes durations the way an operator reads them", () => {
        expect(format_duration(0)).toBe("0.0 s");
        expect(format_duration(59_949)).toBe("59.9 s");
        expect(format_duration(61_000)).toBe("1:01");
        expect(format_duration(3_723_000)).toBe("1:02:03");
    });
});
