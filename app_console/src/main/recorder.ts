// One recording (D-095): every event one live view receives, written to a file in the project.
//
// The MVP Hub has no log storage, so the Console records the log. Only the operator starts a
// recording, over `recording_start`; nothing a device sends starts, stops or marks one, so a Gauge
// cannot. The live view hands each event to `receive` as it arrives, after its dictionary check
// and before the window's coalescing (`live_view.ts`), and each becomes one line queued for the
// writer, which flushes to disk at least once a second (`recording_writer.ts`).
//
// The header is written and fsynced before `start` answers, so a recording that started exists
// on disk with the dictionary that decodes it (invariant 11). An event the writer's queue cannot
// take is counted as the Console's drop and carried by the next event record, and so are the
// drops the device counted in it: the next record's `dropped_since_last` adds them to its own,
// and the totals hold every drop the device reported, a dropped last event's included. Nothing
// is invented to fill the gap, and no count is lost with it (D-095).
//
// A recording stops for one of five reasons: the operator, a storage error, the live view ending,
// the project closing, or the Console quitting. Every stop writes an end record with the reason
// and the totals, then flushes and closes the file; after a storage error nothing more reaches
// the file, and the end record is lost with it. `stop` is idempotent: the first reason wins.

import { randomBytes } from "node:crypto";
import { basename } from "node:path";

import type { RecordingStatus } from "../ipc/console_ipc";
import type { TelemetryEvent } from "../protocol/messages";
import { hex_of } from "../provisioning/project_store";
import type { DictionaryLabels } from "../provisioning/telemetry_view";
import { recording_path_of } from "../recording/recording_files";
import {
    AGE_NEVER_HEARD,
    dictionary_text_of,
    encode_record,
    RECORDING_FORMAT,
    RECORDING_VERSION,
    recording_time_stamp
} from "../recording/recording_format";
import type { EventRecord, RecordingHeader, RecordingSourceRole, RecordingStopReason } from "../recording/recording_format";
import { RecordingWriter } from "../recording/recording_writer";
import type { RecordingClock, RecordingFile } from "../recording/recording_writer";

/** How often a running recording reports its progress to the window, ms. */
export const RECORDING_PROGRESS_INTERVAL_MS = 1000;
/** The longest marker label the operator may write. */
export const MAX_MARKER_LABEL = 200;

export interface RecordingStart {
    project_directory: string;
    project: { project_id_hex: string; name: string; revision: number };
    hub_device_id_hex: string;
    console_id_hex: string;
    console_version: string;
    live_id: string;
    source: { role: RecordingSourceRole; device_id_hex: string; record_name: string | null; hardware: string; firmware: string };
    requested_hz: number;
    granted_hz: number | null;
    /** The canonical dictionary text the live view proved, and its labels. */
    dictionary_text: Uint8Array;
    labels: DictionaryLabels;
    clock: RecordingClock;
    open_file: (path: string) => Promise<RecordingFile>;
    sync_interval_ms?: number;
    progress_interval_ms?: number;
    max_queued_lines?: number;
    /** Every change and every progress tick. */
    on_state: (status: RecordingStatus) => void;
}

const rounded_ms = (ms: number): number => Math.round(ms * 1000) / 1000;

const finite_or_null = (value: number): number | null => (Number.isFinite(value) ? value : null);

export class Recording {
    readonly recording_id: string;
    readonly live_id: string;
    readonly path: string;
    readonly #options: RecordingStart;
    readonly #writer: RecordingWriter;
    readonly #started_ms: number;
    readonly #started_wall_utc: string;
    readonly #identity_hex: string;
    #events = 0;
    #device_dropped = 0;
    #console_dropped = 0;
    #dropped_since_record = 0;
    /** The device's drops carried by events the Console dropped since the last event record. */
    #device_dropped_since_record = 0;
    #markers = 0;
    #stop: Promise<RecordingStatus> | null = null;
    #stop_reason: RecordingStopReason | null = null;
    #message: string | null = null;
    #stopped_ms: number | null = null;
    #cancel_progress: (() => void) | null = null;

    private constructor(options: RecordingStart, recording_id: string, path: string, file: RecordingFile, started_ms: number, started_wall_ms: number) {
        this.#options = options;
        this.recording_id = recording_id;
        this.live_id = options.live_id;
        this.path = path;
        this.#started_ms = started_ms;
        this.#started_wall_utc = new Date(started_wall_ms).toISOString();
        this.#identity_hex = hex_of(options.labels.identity);
        this.#writer = new RecordingWriter({
            file,
            clock: options.clock,
            ...(options.sync_interval_ms === undefined ? {} : { sync_interval_ms: options.sync_interval_ms }),
            ...(options.max_queued_lines === undefined ? {} : { max_queued_lines: options.max_queued_lines }),
            on_error: (error) => {
                void this.stop("storage_error", `the recording could not be written: ${error.message}`);
            }
        });
    }

    /**
     * Creates the file and writes the header. `attach` is called the moment the header is
     * queued, so the caller taps the live view before anything can arrive unrecorded; the answer
     * comes once the header is on disk.
     */
    static async start(options: RecordingStart, attach: (recording: Recording) => void): Promise<Recording> {
        const clock = options.clock;
        const id_wall_ms = clock.wall_ms();
        const recording_id = `${recording_time_stamp(id_wall_ms)}-${randomBytes(3).toString("hex")}`;
        const path = recording_path_of(options.project_directory, recording_id);
        const file = await options.open_file(path);
        const started_ms = clock.monotonic_ms();
        const started_wall_ms = clock.wall_ms();
        const recording = new Recording(options, recording_id, path, file, started_ms, started_wall_ms);
        const header: RecordingHeader = {
            type: "header",
            format: RECORDING_FORMAT,
            version: RECORDING_VERSION,
            recording_id,
            project: options.project,
            hub_device_id_hex: options.hub_device_id_hex,
            console_id_hex: options.console_id_hex,
            console_version: options.console_version,
            source: options.source,
            started: { wall_utc: recording.#started_wall_utc, wall_ms: started_wall_ms, console_monotonic_ms: rounded_ms(started_ms) },
            requested_hz: options.requested_hz,
            granted_hz: options.granted_hz,
            dictionary: {
                name: options.labels.name,
                sha256_hex: recording.#identity_hex,
                text_encoding: "latin1",
                text: dictionary_text_of(options.dictionary_text)
            }
        };
        recording.#writer.append(encode_record(header), false);
        attach(recording);
        try {
            await recording.#writer.flush();
        } catch {
            // The writer's on_error has already stopped the recording as a storage error.
        }
        if (recording.#stop === null) {
            recording.#schedule_progress();
            options.on_state(recording.status());
        }
        return recording;
    }

    get running(): boolean {
        return this.#stop === null;
    }

    /** The stop under way, if one is. */
    get stopping(): Promise<RecordingStatus> | null {
        return this.#stop;
    }

    status(): RecordingStatus {
        const now = this.#stopped_ms ?? this.#options.clock.monotonic_ms();
        return {
            recording_id: this.recording_id,
            live_id: this.live_id,
            file_name: basename(this.path),
            source: {
                role: this.#options.source.role,
                device_id_hex: this.#options.source.device_id_hex,
                record_name: this.#options.source.record_name
            },
            state: this.#stop === null ? "recording" : "stopped",
            started_wall_utc: this.#started_wall_utc,
            duration_ms: Math.max(0, Math.round(now - this.#started_ms)),
            events: this.#events,
            device_dropped: this.#device_dropped,
            console_dropped: this.#console_dropped,
            markers: this.#markers,
            bytes_written: this.#writer.bytes_written,
            stop_reason: this.#stop_reason,
            message: this.#message
        };
    }

    /** One event from the live view, as it arrived. */
    receive(event: TelemetryEvent): void {
        if (this.#stop !== null) {
            return;
        }
        if (hex_of(event.dictionary_sha256) !== this.#identity_hex) {
            // The live view refuses such an event before it reaches here and ends itself;
            // nothing under another dictionary is written under this header (invariant 1).
            return;
        }
        const labels = this.#options.labels;
        const record: EventRecord = {
            type: "event",
            console_ms: this.#since_start(),
            sequence: event.sequence,
            hub_monotonic_us: event.monotonic_us,
            dropped_since_last: event.dropped_since_last + this.#device_dropped_since_record,
            console_dropped_since_last: this.#dropped_since_record,
            groups: event.ages.map((age) => ({
                group: age.acquisition_group,
                name: labels.groups[age.acquisition_group] ?? `group ${String(age.acquisition_group)}`,
                age_ms: age.age_ms >= AGE_NEVER_HEARD ? null : age.age_ms,
                stale: age.stale
            })),
            signals: event.signals.map((signal) => ({
                slot: signal.slot,
                name: labels.slots.get(signal.slot)?.name ?? `slot ${String(signal.slot)}`,
                group: signal.acquisition_group,
                value: signal.valid ? finite_or_null(signal.value) : null,
                valid: signal.valid
            }))
        };
        // Every drop the device reported is in the totals, whether or not its event was written.
        this.#device_dropped += event.dropped_since_last;
        if (this.#writer.append(encode_record(record), true)) {
            this.#events += 1;
            this.#dropped_since_record = 0;
            this.#device_dropped_since_record = 0;
        } else {
            this.#console_dropped += 1;
            this.#dropped_since_record += 1;
            this.#device_dropped_since_record += event.dropped_since_last;
        }
    }

    /** The live view lost its link, or subscribed again. */
    link(state: "reconnecting" | "live", granted_hz: number | null, message: string | null): void {
        if (this.#stop !== null) {
            return;
        }
        this.#writer.append(encode_record({ type: "link", console_ms: this.#since_start(), state, granted_hz, message }), false);
    }

    /** The operator's marker. */
    mark(label: string): RecordingStatus {
        if (this.#stop === null) {
            const wall_utc = new Date(this.#options.clock.wall_ms()).toISOString();
            if (this.#writer.append(encode_record({ type: "marker", console_ms: this.#since_start(), wall_utc, label }), false)) {
                this.#markers += 1;
            }
            this.#options.on_state(this.status());
        }
        return this.status();
    }

    /** Writes the end record, flushes and closes. The first reason given is the one kept. */
    stop(reason: RecordingStopReason, message: string | null = null): Promise<RecordingStatus> {
        if (this.#stop === null) {
            this.#stop = this.#finish(reason, message);
        }
        return this.#stop;
    }

    async #finish(reason: RecordingStopReason, message: string | null): Promise<RecordingStatus> {
        this.#stop_reason = reason;
        this.#message = message;
        this.#cancel_progress?.();
        this.#cancel_progress = null;
        this.#stopped_ms = this.#options.clock.monotonic_ms();
        this.#writer.append(encode_record({
            type: "end",
            console_ms: this.#since_start(),
            wall_utc: new Date(this.#options.clock.wall_ms()).toISOString(),
            reason,
            message,
            events: this.#events,
            device_dropped: this.#device_dropped,
            console_dropped: this.#console_dropped,
            markers: this.#markers
        }), false);
        await this.#writer.close();
        const status = this.status();
        this.#options.on_state(status);
        return status;
    }

    #since_start(): number {
        return rounded_ms(this.#options.clock.monotonic_ms() - this.#started_ms);
    }

    #schedule_progress(): void {
        this.#cancel_progress = this.#options.clock.set_timer(() => {
            this.#cancel_progress = null;
            if (this.#stop === null) {
                this.#options.on_state(this.status());
                this.#schedule_progress();
            }
        }, this.#options.progress_interval_ms ?? RECORDING_PROGRESS_INTERVAL_MS);
    }
}
