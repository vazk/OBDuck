// The recording file: its header (invariant 11), a round trip of every record type, a torn last
// line ignored, a dictionary that does not match its hash refused, and the CSV export.

import { createHash } from "node:crypto";
import { mkdir, mkdtemp, readdir, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";

import { afterEach, beforeEach, describe, expect, it } from "vitest";

import { RecordingCsv } from "./recording_csv";
import { export_recording_csv, list_recording_files, recording_path_of } from "./recording_files";
import {
    dictionary_text_of,
    encode_record,
    parse_header,
    read_recording_text,
    RECORDING_FORMAT,
    RECORDING_VERSION,
    RecordingFormatError,
    recording_time_stamp
} from "./recording_format";
import type { EndRecord, EventRecord, LinkRecord, MarkerRecord, RecordingHeader, RecordingRecord } from "./recording_format";

const DICTIONARY_PATH = resolve(__dirname, "../../../schema/generated/sigdict_canonical_v1.txt");

let dictionary = new Uint8Array(0);
let scratch = "";

beforeEach(async () => {
    dictionary = Uint8Array.from(await readFile(DICTIONARY_PATH));
    scratch = await mkdtemp(join(tmpdir(), "obduck-recording-"));
});

afterEach(async () => {
    await rm(scratch, { recursive: true, force: true });
});

const RECORDING_ID = "20261224T153012Z-a1b2c3";

const header_of = (text: Uint8Array = dictionary): RecordingHeader => ({
    type: "header",
    format: RECORDING_FORMAT,
    version: RECORDING_VERSION,
    recording_id: RECORDING_ID,
    project: { project_id_hex: "11".repeat(16), name: "2014 Subaru WRX STI", revision: 4 },
    hub_device_id_hex: "22".repeat(16),
    console_id_hex: "33".repeat(16),
    console_version: "0.0.0",
    source: { role: "bridge", device_id_hex: "44".repeat(16), record_name: "bridge-1", hardware: "sim-hw", firmware: "0.3.0" },
    started: { wall_utc: "2026-12-24T15:30:12.000Z", wall_ms: Date.UTC(2026, 11, 24, 15, 30, 12), console_monotonic_ms: 1234.5 },
    requested_hz: 20,
    granted_hz: 20,
    dictionary: {
        name: "obduck_mvp",
        sha256_hex: createHash("sha256").update(text).digest("hex"),
        text_encoding: "latin1",
        text: dictionary_text_of(text)
    }
});

const event_of = (sequence: number, overrides: Partial<EventRecord> = {}): EventRecord => ({
    type: "event",
    console_ms: sequence * 50,
    sequence,
    hub_monotonic_us: sequence * 50_000,
    dropped_since_last: 0,
    console_dropped_since_last: 0,
    groups: [
        { group: 0, name: "passive_engine", age_ms: 20, stale: false },
        { group: 1, name: "passive_vehicle", age_ms: 40, stale: false }
    ],
    signals: [
        { slot: 0, name: "engine_rpm", group: 0, value: 3000 + sequence, valid: true },
        { slot: 1, name: "vehicle_speed", group: 1, value: 88.5, valid: true }
    ],
    ...overrides
});

const marker: MarkerRecord = { type: "marker", console_ms: 120, wall_utc: "2026-12-24T15:30:12.120Z", label: "launch, 2nd gear" };
const link: LinkRecord = { type: "link", console_ms: 300, state: "reconnecting", granted_hz: null, message: "the link went away" };
const end: EndRecord = {
    type: "end",
    console_ms: 900,
    wall_utc: "2026-12-24T15:30:12.900Z",
    reason: "operator",
    message: null,
    events: 3,
    device_dropped: 4,
    console_dropped: 1,
    markers: 1
};

const file_of = (header: RecordingHeader, records: RecordingRecord[]): string =>
    [header, ...records].map((record) => encode_record(record)).join("");

describe("the recording header", () => {
    it("carries the dictionary itself, the project, the Hub, the Console, the source and the clocks", () => {
        const line = encode_record(header_of());
        expect(line.endsWith("\n")).toBe(true);
        expect(line.slice(0, -1)).not.toContain("\n");
        const header = parse_header(line.slice(0, -1));
        expect(header).toEqual(header_of());
        // Invariant 11: the text, not only its hash, and the text proves the hash.
        expect(Buffer.from(header.dictionary.text, "latin1").equals(Buffer.from(dictionary))).toBe(true);
        expect(header.dictionary.sha256_hex).toBe(createHash("sha256").update(dictionary).digest("hex"));
    });

    it("refuses a dictionary whose text does not hash to the SHA-256 the header names", () => {
        const forged = header_of();
        forged.dictionary.text = forged.dictionary.text.replace("slot.000.unit=rpm", "slot.000.unit=kph");
        const text = file_of(forged, [event_of(1)]);
        expect(() => read_recording_text(text)).toThrow(RecordingFormatError);
        expect(() => read_recording_text(text)).toThrow(/hashes to [0-9a-f]{64}, not the/u);
    });

    it("refuses a file with no header, another format, or a newer version", () => {
        expect(() => read_recording_text(encode_record(event_of(1)))).toThrow(/no header/u);
        expect(() => read_recording_text("")).toThrow(/no header/u);
        const other = JSON.stringify({ ...header_of(), format: "something-else" });
        expect(() => read_recording_text(`${other}\n`)).toThrow(/not an obduck-console-recording file/u);
        const newer = JSON.stringify({ ...header_of(), version: 2 });
        expect(() => read_recording_text(`${newer}\n`)).toThrow(/version 2/u);
    });

    it("names the file by its UTC start", () => {
        expect(recording_time_stamp(Date.UTC(2026, 11, 24, 15, 30, 12, 345))).toBe("20261224T153012Z");
    });
});

describe("reading a recording", () => {
    it("round-trips every record type in order", () => {
        const records: RecordingRecord[] = [
            event_of(1),
            marker,
            event_of(2, { dropped_since_last: 4 }),
            link,
            event_of(3, { console_dropped_since_last: 1 }),
            end
        ];
        const parsed = read_recording_text(file_of(header_of(), records));
        expect(parsed.header).toEqual(header_of());
        expect(parsed.records).toEqual(records);
        expect(parsed.ended).toBe(true);
        expect(parsed.torn_tail).toBe(false);
    });

    it("ignores a torn last line, and keeps an unterminated last line that is whole", () => {
        const whole = file_of(header_of(), [event_of(1), event_of(2)]);
        const torn = `${whole}${encode_record(event_of(3)).slice(0, 40)}`;
        const parsed = read_recording_text(torn);
        expect(parsed.records.map((record) => record.type === "event" ? record.sequence : null)).toEqual([1, 2]);
        expect(parsed.torn_tail).toBe(true);
        expect(parsed.ended).toBe(false);

        const unterminated = whole.slice(0, -1);
        const kept = read_recording_text(unterminated);
        expect(kept.records).toHaveLength(2);
        expect(kept.torn_tail).toBe(false);
    });

    it("refuses a header torn by a cut, and skips and counts a bad line that is not the last", () => {
        const header_line = encode_record(header_of());
        expect(() => read_recording_text(header_line.slice(0, 100))).toThrow(/no complete header/u);
        // One bad line costs that line, not the file: the records around it are read, and the
        // reader says how many it skipped.
        const corrupt = `${header_line}{"type":"event","sequ\n${encode_record(event_of(2))}{"type":"nonsense"}\n${encode_record(end)}`;
        const parsed = read_recording_text(corrupt);
        expect(parsed.records.map((record) => record.type)).toEqual(["event", "end"]);
        expect(parsed.corrupt_lines).toBe(2);
        expect(parsed.torn_tail).toBe(false);
        expect(parsed.ended).toBe(true);
        expect(read_recording_text(file_of(header_of(), [event_of(1)])).corrupt_lines).toBe(0);
        // The header is still all or nothing.
        expect(() => read_recording_text(`{"type":"header"\n${encode_record(event_of(1))}`)).toThrow(RecordingFormatError);
        const after_end = file_of(header_of(), [end, event_of(9)]);
        expect(() => read_recording_text(after_end)).toThrow(/follows the end record/u);
    });
});

describe("CSV export", () => {
    it("has one column per signal name, and an empty cell wherever a value may not be shown", () => {
        const csv = new RecordingCsv(header_of());
        expect(csv.columns.slice(0, 7)).toEqual([
            "kind", "console_ms", "hub_monotonic_us", "sequence", "device_dropped_since_last", "console_dropped_since_last", "note"
        ]);
        expect(csv.columns).toContain("engine_rpm");
        expect(csv.columns).toContain("vehicle_speed");
        const rpm = csv.columns.indexOf("engine_rpm");
        const speed = csv.columns.indexOf("vehicle_speed");
        const cells = (row: string): string[] => row.replace(/\r\n$/u, "").split(",");

        const shown = cells(csv.row(event_of(1, { dropped_since_last: 2 })));
        expect(shown.slice(0, 6)).toEqual(["event", "50", "50000", "1", "2", "0"]);
        expect(shown[rpm]).toBe("3001");
        expect(shown[speed]).toBe("88.5");

        // Not valid; a stale group; a group past its max age; a group never heard.
        const invalid = cells(csv.row(event_of(2, {
            signals: [{ slot: 0, name: "engine_rpm", group: 0, value: null, valid: false }]
        })));
        expect(invalid[rpm]).toBe("");
        const stale = cells(csv.row(event_of(3, {
            groups: [{ group: 0, name: "passive_engine", age_ms: 20, stale: true }, { group: 1, name: "passive_vehicle", age_ms: 40, stale: false }]
        })));
        expect(stale[rpm]).toBe("");
        expect(stale[speed]).toBe("88.5");
        const too_old = cells(csv.row(event_of(4, {
            groups: [{ group: 0, name: "passive_engine", age_ms: 201, stale: false }, { group: 1, name: "passive_vehicle", age_ms: 40, stale: false }]
        })));
        expect(too_old[rpm]).toBe("");
        const never = cells(csv.row(event_of(5, {
            groups: [{ group: 0, name: "passive_engine", age_ms: null, stale: false }, { group: 1, name: "passive_vehicle", age_ms: 40, stale: false }]
        })));
        expect(never[rpm]).toBe("");

        // Markers carry the operator's words, quoted, and never as a formula.
        expect(csv.row(marker)).toMatch(/^marker,120,,,,,"launch, 2nd gear",/u);
        expect(csv.row({ ...marker, label: "=HYPERLINK(1)" })).toMatch(/^marker,120,,,,,'=HYPERLINK\(1\),/u);
        expect(csv.row(end)).toMatch(/^end,900,,,,,operator,/u);
        expect(csv.rows).toBe(8);
    });

    it("exports a file beside the recording, leaving out a torn tail, and refuses a forged dictionary", async () => {
        const path = recording_path_of(scratch, RECORDING_ID);
        const records = [event_of(1), marker, event_of(2)];
        await mkdir(join(scratch, "recordings"));
        await writeFile(path, `${file_of(header_of(), records)}{"type":"ev`);

        const exported = await export_recording_csv(path);
        expect(exported.csv_path).toBe(join(scratch, "recordings", `${RECORDING_ID}.csv`));
        expect(exported).toMatchObject({ rows: 3, torn_tail: true, ended: false, corrupt_lines: 0 });
        const lines = (await readFile(exported.csv_path, "utf8")).split("\r\n").filter((line) => line !== "");
        expect(lines).toHaveLength(4);
        expect(lines[0]?.startsWith("kind,console_ms")).toBe(true);
        expect(exported.columns).toBe(lines[0]?.split(",").length);

        const listed = await list_recording_files(scratch);
        expect(listed).toHaveLength(1);
        expect(listed[0]).toMatchObject({ recording_id: RECORDING_ID, problem: null, end: null });
        expect(listed[0]?.header?.source.record_name).toBe("bridge-1");

        // A bad line in the middle is left out of the CSV and counted.
        await writeFile(path, `${file_of(header_of(), [event_of(1)])}not a record\n${file_of(header_of(), [event_of(2)]).split("\n").slice(1).join("\n")}`);
        expect(await export_recording_csv(path)).toMatchObject({ rows: 2, torn_tail: false, corrupt_lines: 1 });

        const forged = header_of();
        forged.dictionary.sha256_hex = "ab".repeat(32);
        await writeFile(path, file_of(forged, records));
        await expect(export_recording_csv(path)).rejects.toBeInstanceOf(RecordingFormatError);
        const relisted = await list_recording_files(scratch);
        expect(relisted[0]?.problem).toMatch(/hashes to/u);
        expect(relisted[0]?.header).toBeNull();
        // The refused export left the earlier CSV alone and no temporary file behind.
        expect((await readdir(join(scratch, "recordings"))).sort()).toEqual([`${RECORDING_ID}.csv`, `${RECORDING_ID}.obrec`]);
    });
});
