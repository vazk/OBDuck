// The Console's recording file (D-095): newline-delimited JSON, one record per line.
//
// In MVP the Hub has no log storage, so the Console records what it receives. A recording is
// what one live view received, at the rate it subscribed: every `TelemetryEvent`, written as it
// arrives and before the window's coalescing. A dropped event is counted, never invented, and
// raw CAN is never in it (it stays the USB CAN interface's development capture path).
//
// The first line is the header. Invariant 11: it carries the dictionary that decodes the
// recording, as its full canonical text with its SHA-256, not only a hash, beside the project
// and its revision, the Hub's stable ID, the Console ID, the source device, the Console's wall
// clock and monotonic time at the start, and the granted rate. Then, in arrival order:
//
//   event   one TelemetryEvent: the Hub's sequence and monotonic time, every signal's slot,
//           name, group, value and validity, every group's age and staleness as the device
//           reported them, the device's `dropped_since_last` (plus the device's drops carried
//           by events the Console could not write since the last event record), and the events
//           the Console itself could not write since then (`console_dropped_since_last`).
//   marker  the operator's label, with Console time.
//   link    the live view lost its link (`reconnecting`) or subscribed again (`live`): a gap
//           in the events, and a Hub that may have restarted, are explained, not guessed at.
//   end     why the recording stopped, with its totals. A file without one was cut short.
//
// Every record but the header carries `console_ms`, the Console's monotonic time since the
// recording started. Times and ages from the device are the Hub's (D-069).
//
// A reader ignores a torn last line (a power cut during the last append), and refuses a file
// whose header is missing, is not this format, or whose dictionary text does not hash to the
// SHA-256 it names: a recording that cannot prove its dictionary is not decoded (invariant 1).
// Any other line that does not read is corruption of that line alone: it is skipped and counted
// (`corrupt_lines`), and the records around it are read, so one bad line never costs the file.
// A record after the end record is still refused: the file was not written by this recorder.

import { createHash } from "node:crypto";

export const RECORDING_FORMAT = "obduck-console-recording";
export const RECORDING_VERSION = 1;
export const RECORDING_EXTENSION = ".obrec";
/** Where a project keeps its recordings, under its directory. */
export const RECORDINGS_DIRECTORY = "recordings";

/** `<UTC start, basic ISO 8601>-<6 random hex digits>`, e.g. `20261224T153012Z-a1b2c3`. */
export const RECORDING_ID_PATTERN = /^\d{8}T\d{6}Z-[0-9a-f]{6}$/u;

/** The device's "never heard" age sentinel; a record writes it as a null age. */
export const AGE_NEVER_HEARD = 0xffff;

/**
 * operator          the operator stopped it.
 * storage_error     a write or a flush failed; the file holds what was flushed before.
 * live_view_ended   the live view it records stopped or failed.
 * project_closed    the project was closed, which stops its live views.
 * console_closed    the Console quit.
 * source_changed    the live view reconnected to another unit than the header's source.
 */
export type RecordingStopReason = "operator" | "storage_error" | "live_view_ended" | "project_closed" | "console_closed" | "source_changed";

export const RECORDING_STOP_REASONS: readonly RecordingStopReason[] = [
    "operator",
    "storage_error",
    "live_view_ended",
    "project_closed",
    "console_closed",
    "source_changed"
];

export type RecordingSourceRole = "hub" | "bridge";

export interface RecordingHeader {
    type: "header";
    format: typeof RECORDING_FORMAT;
    version: number;
    recording_id: string;
    project: { project_id_hex: string; name: string; revision: number };
    /** The project's Hub, whichever device the events came through. */
    hub_device_id_hex: string;
    /** D-084: the Console's 16-byte ID, as in the project. */
    console_id_hex: string;
    console_version: string;
    source: {
        role: RecordingSourceRole;
        device_id_hex: string;
        /** The project's record for the device, when it has one. */
        record_name: string | null;
        hardware: string;
        firmware: string;
    };
    started: {
        /** The Console's wall clock, ISO 8601 UTC. */
        wall_utc: string;
        /** The same instant, ms since the Unix epoch. */
        wall_ms: number;
        /** The Console's monotonic clock at the same instant, ms. `console_ms` counts from here. */
        console_monotonic_ms: number;
    };
    requested_hz: number;
    granted_hz: number | null;
    dictionary: {
        name: string;
        sha256_hex: string;
        /** Each byte of the canonical text is one character (latin1), so the hash is checkable. */
        text_encoding: "latin1";
        text: string;
    };
}

export interface RecordedGroup {
    group: number;
    name: string;
    /** The device's age, ms; null for its "never heard" sentinel. */
    age_ms: number | null;
    /** As the device reported it. */
    stale: boolean;
}

export interface RecordedSignal {
    slot: number;
    name: string;
    group: number;
    /** Null when the device marked the signal not valid, or sent a value JSON cannot hold. */
    value: number | null;
    /** As the device reported it. A stale group's members are no data whatever this says. */
    valid: boolean;
}

export interface EventRecord {
    type: "event";
    console_ms: number;
    sequence: number;
    hub_monotonic_us: number;
    dropped_since_last: number;
    console_dropped_since_last: number;
    groups: RecordedGroup[];
    signals: RecordedSignal[];
}

export interface MarkerRecord {
    type: "marker";
    console_ms: number;
    wall_utc: string;
    label: string;
}

export interface LinkRecord {
    type: "link";
    console_ms: number;
    state: "reconnecting" | "live";
    granted_hz: number | null;
    message: string | null;
}

export interface EndRecord {
    type: "end";
    console_ms: number;
    wall_utc: string;
    reason: RecordingStopReason;
    message: string | null;
    events: number;
    device_dropped: number;
    console_dropped: number;
    markers: number;
}

export type RecordingRecord = EventRecord | MarkerRecord | LinkRecord | EndRecord;

/** The file is not a recording this Console can read, or its dictionary is not proven. */
export class RecordingFormatError extends Error {}

const sha256_hex = (bytes: Uint8Array): string => createHash("sha256").update(bytes).digest("hex");

/** The canonical dictionary bytes as the header carries them. */
export const dictionary_text_of = (bytes: Uint8Array): string => Buffer.from(bytes).toString("latin1");

/** The header's dictionary text back to the bytes its hash covers. */
export const dictionary_bytes_of = (header: RecordingHeader): Uint8Array =>
    Uint8Array.from(Buffer.from(header.dictionary.text, "latin1"));

/** One record as its line, newline included. */
export const encode_record = (record: RecordingHeader | RecordingRecord): string => `${JSON.stringify(record)}\n`;

// --- reading -----------------------------------------------------------------------------------

type Fields = Record<string, unknown>;

const object_at = (value: unknown, where: string): Fields => {
    if (value === null || typeof value !== "object" || Array.isArray(value)) {
        throw new RecordingFormatError(`${where} is not an object`);
    }
    return value as Fields;
};

const string_at = (fields: Fields, key: string, where: string): string => {
    const value = fields[key];
    if (typeof value !== "string") {
        throw new RecordingFormatError(`${where}.${key} is not a string`);
    }
    return value;
};

const nullable_string_at = (fields: Fields, key: string, where: string): string | null =>
    fields[key] === null ? null : string_at(fields, key, where);

const number_at = (fields: Fields, key: string, where: string): number => {
    const value = fields[key];
    if (typeof value !== "number" || !Number.isFinite(value)) {
        throw new RecordingFormatError(`${where}.${key} is not a number`);
    }
    return value;
};

const nullable_number_at = (fields: Fields, key: string, where: string): number | null =>
    fields[key] === null ? null : number_at(fields, key, where);

const boolean_at = (fields: Fields, key: string, where: string): boolean => {
    const value = fields[key];
    if (typeof value !== "boolean") {
        throw new RecordingFormatError(`${where}.${key} is not a boolean`);
    }
    return value;
};

const array_at = (fields: Fields, key: string, where: string): unknown[] => {
    const value = fields[key];
    if (!Array.isArray(value)) {
        throw new RecordingFormatError(`${where}.${key} is not a list`);
    }
    return value;
};

const json_of = (line: string, where: string): Fields => {
    let parsed: unknown;
    try {
        parsed = JSON.parse(line);
    } catch {
        throw new RecordingFormatError(`${where} is not JSON`);
    }
    return object_at(parsed, where);
};

/**
 * The header from the file's first line, checked: this format, a version this Console reads, and
 * a dictionary whose text hashes to the SHA-256 it names (invariant 11).
 */
export const parse_header = (line: string): RecordingHeader => {
    const fields = json_of(line, "the first line");
    if (fields["type"] !== "header") {
        throw new RecordingFormatError("the recording has no header: its first line is not one");
    }
    if (fields["format"] !== RECORDING_FORMAT) {
        throw new RecordingFormatError(`the file is not an ${RECORDING_FORMAT} file`);
    }
    const version = number_at(fields, "version", "header");
    if (version !== RECORDING_VERSION) {
        throw new RecordingFormatError(`the recording is format version ${String(version)}; this Console reads version ${String(RECORDING_VERSION)}`);
    }
    const project = object_at(fields["project"], "header.project");
    const source = object_at(fields["source"], "header.source");
    const started = object_at(fields["started"], "header.started");
    const dictionary = object_at(fields["dictionary"], "header.dictionary");
    const role = source["role"];
    if (role !== "hub" && role !== "bridge") {
        throw new RecordingFormatError("header.source.role is neither hub nor bridge");
    }
    if (dictionary["text_encoding"] !== "latin1") {
        throw new RecordingFormatError("header.dictionary.text_encoding is not latin1");
    }
    const header: RecordingHeader = {
        type: "header",
        format: RECORDING_FORMAT,
        version,
        recording_id: string_at(fields, "recording_id", "header"),
        project: {
            project_id_hex: string_at(project, "project_id_hex", "header.project"),
            name: string_at(project, "name", "header.project"),
            revision: number_at(project, "revision", "header.project")
        },
        hub_device_id_hex: string_at(fields, "hub_device_id_hex", "header"),
        console_id_hex: string_at(fields, "console_id_hex", "header"),
        console_version: string_at(fields, "console_version", "header"),
        source: {
            role,
            device_id_hex: string_at(source, "device_id_hex", "header.source"),
            record_name: nullable_string_at(source, "record_name", "header.source"),
            hardware: string_at(source, "hardware", "header.source"),
            firmware: string_at(source, "firmware", "header.source")
        },
        started: {
            wall_utc: string_at(started, "wall_utc", "header.started"),
            wall_ms: number_at(started, "wall_ms", "header.started"),
            console_monotonic_ms: number_at(started, "console_monotonic_ms", "header.started")
        },
        requested_hz: number_at(fields, "requested_hz", "header"),
        granted_hz: nullable_number_at(fields, "granted_hz", "header"),
        dictionary: {
            name: string_at(dictionary, "name", "header.dictionary"),
            sha256_hex: string_at(dictionary, "sha256_hex", "header.dictionary"),
            text_encoding: "latin1",
            text: string_at(dictionary, "text", "header.dictionary")
        }
    };
    if (!/^[0-9a-f]{64}$/u.test(header.dictionary.sha256_hex)) {
        throw new RecordingFormatError("header.dictionary.sha256_hex is not a full SHA-256");
    }
    const actual = sha256_hex(dictionary_bytes_of(header));
    if (actual !== header.dictionary.sha256_hex) {
        throw new RecordingFormatError(
            `the recording's dictionary text hashes to ${actual}, not the ${header.dictionary.sha256_hex} its header names, so nothing in it is decoded`
        );
    }
    return header;
};

const parse_group = (raw: unknown, where: string): RecordedGroup => {
    const fields = object_at(raw, where);
    return {
        group: number_at(fields, "group", where),
        name: string_at(fields, "name", where),
        age_ms: nullable_number_at(fields, "age_ms", where),
        stale: boolean_at(fields, "stale", where)
    };
};

const parse_signal = (raw: unknown, where: string): RecordedSignal => {
    const fields = object_at(raw, where);
    return {
        slot: number_at(fields, "slot", where),
        name: string_at(fields, "name", where),
        group: number_at(fields, "group", where),
        value: nullable_number_at(fields, "value", where),
        valid: boolean_at(fields, "valid", where)
    };
};

/** One record after the header. `where` names the line for the refusal. */
export const parse_record = (line: string, where: string): RecordingRecord => {
    const fields = json_of(line, where);
    const type = fields["type"];
    if (type === "event") {
        return {
            type,
            console_ms: number_at(fields, "console_ms", where),
            sequence: number_at(fields, "sequence", where),
            hub_monotonic_us: number_at(fields, "hub_monotonic_us", where),
            dropped_since_last: number_at(fields, "dropped_since_last", where),
            console_dropped_since_last: number_at(fields, "console_dropped_since_last", where),
            groups: array_at(fields, "groups", where).map((group, index) => parse_group(group, `${where} group ${String(index)}`)),
            signals: array_at(fields, "signals", where).map((signal, index) => parse_signal(signal, `${where} signal ${String(index)}`))
        };
    }
    if (type === "marker") {
        return {
            type,
            console_ms: number_at(fields, "console_ms", where),
            wall_utc: string_at(fields, "wall_utc", where),
            label: string_at(fields, "label", where)
        };
    }
    if (type === "link") {
        const state = fields["state"];
        if (state !== "reconnecting" && state !== "live") {
            throw new RecordingFormatError(`${where}.state is neither reconnecting nor live`);
        }
        return {
            type,
            console_ms: number_at(fields, "console_ms", where),
            state,
            granted_hz: nullable_number_at(fields, "granted_hz", where),
            message: nullable_string_at(fields, "message", where)
        };
    }
    if (type === "end") {
        const reason = fields["reason"];
        if (typeof reason !== "string" || !(RECORDING_STOP_REASONS as readonly string[]).includes(reason)) {
            throw new RecordingFormatError(`${where}.reason is not a stop reason this Console knows`);
        }
        return {
            type,
            console_ms: number_at(fields, "console_ms", where),
            wall_utc: string_at(fields, "wall_utc", where),
            reason: reason as RecordingStopReason,
            message: nullable_string_at(fields, "message", where),
            events: number_at(fields, "events", where),
            device_dropped: number_at(fields, "device_dropped", where),
            console_dropped: number_at(fields, "console_dropped", where),
            markers: number_at(fields, "markers", where)
        };
    }
    throw new RecordingFormatError(`${where} is not a record type this Console knows`);
};

/** Cuts a byte stream into lines; what follows the last newline is held until `finish`. */
export class LineSplitter {
    #rest = "";

    /** The complete lines this chunk finished, without their newlines. */
    push(chunk: string): string[] {
        const text = this.#rest + chunk;
        const lines = text.split("\n");
        this.#rest = lines.pop() ?? "";
        return lines;
    }

    /** What followed the last newline, or null when the stream ended on one. */
    finish(): string | null {
        const rest = this.#rest;
        this.#rest = "";
        return rest === "" ? null : rest;
    }
}

/**
 * Reads records line by line, in order. The first line must be the header; a record after the
 * `end` record is refused. The last line, when the stream did not end with a newline, is the one
 * a power cut can tear: it is kept when it reads, and ignored (`torn_tail`) when it does not. Any
 * other line that does not read is skipped and counted in `corrupt_lines`.
 */
export class RecordingReader {
    #splitter = new LineSplitter();
    #header: RecordingHeader | null = null;
    #line = 0;
    #ended = false;
    #torn_tail = false;
    #corrupt_lines = 0;
    readonly #on_record: (record: RecordingRecord) => void;

    constructor(on_record: (record: RecordingRecord) => void) {
        this.#on_record = on_record;
    }

    get header(): RecordingHeader | null {
        return this.#header;
    }

    get ended(): boolean {
        return this.#ended;
    }

    get torn_tail(): boolean {
        return this.#torn_tail;
    }

    /** Lines after the header, other than a torn last one, that did not read and were skipped. */
    get corrupt_lines(): number {
        return this.#corrupt_lines;
    }

    push(chunk: string): void {
        for (const line of this.#splitter.push(chunk)) {
            this.#take(line, false);
        }
    }

    /** The stream is over. Refuses a recording with no header at all. */
    finish(): RecordingHeader {
        const rest = this.#splitter.finish();
        if (rest !== null) {
            this.#take(rest, true);
        }
        if (this.#header === null) {
            throw new RecordingFormatError("the recording has no header");
        }
        return this.#header;
    }

    #take(line: string, last_unterminated: boolean): void {
        this.#line += 1;
        const where = `line ${String(this.#line)}`;
        if (this.#header === null) {
            if (last_unterminated) {
                // A header torn by a power cut is still no header.
                throw new RecordingFormatError("the recording has no complete header");
            }
            this.#header = parse_header(line);
            return;
        }
        let record: RecordingRecord;
        try {
            record = parse_record(line, where);
        } catch {
            if (last_unterminated) {
                this.#torn_tail = true;
            } else {
                this.#corrupt_lines += 1;
            }
            return;
        }
        if (this.#ended) {
            throw new RecordingFormatError(`${where} follows the end record`);
        }
        if (record.type === "end") {
            this.#ended = true;
        }
        this.#on_record(record);
    }
}

export interface ParsedRecording {
    header: RecordingHeader;
    records: RecordingRecord[];
    /** The last line was torn and was ignored. */
    torn_tail: boolean;
    /** The recording has its end record. */
    ended: boolean;
    /** Lines that did not read and were skipped, a torn last line not counted. */
    corrupt_lines: number;
}

/** A whole recording held in memory: for tests and small files. Export streams instead. */
export const read_recording_text = (text: string): ParsedRecording => {
    const records: RecordingRecord[] = [];
    const reader = new RecordingReader((record) => {
        records.push(record);
    });
    reader.push(text);
    const header = reader.finish();
    return { header, records, torn_tail: reader.torn_tail, ended: reader.ended, corrupt_lines: reader.corrupt_lines };
};

/** `20261224T153012Z` from a wall-clock instant. */
export const recording_time_stamp = (wall_ms: number): string =>
    new Date(wall_ms).toISOString().replace(/\.\d{3}Z$/u, "Z").replace(/[-:]/gu, "");
