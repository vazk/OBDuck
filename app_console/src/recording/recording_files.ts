// A project's recordings on disk: the file a recording appends to, and the readers that list
// and stream them.
//
// A recording lives at `<project>/recordings/<recording_id>.obrec`. The project directory is
// outside every git work tree (the project model refuses one inside), so a vehicle log is never
// committed. The file is created exclusively, 0600, and its directory is fsynced once so the new
// name survives a power cut as well as the lines in it.

import { randomUUID } from "node:crypto";
import { createReadStream } from "node:fs";
import { mkdir, open, readdir, rename, stat, unlink } from "node:fs/promises";
import { basename, dirname, join } from "node:path";

import { RecordingCsv } from "./recording_csv";
import {
    parse_header,
    parse_record,
    RECORDING_EXTENSION,
    RECORDING_ID_PATTERN,
    RecordingFormatError,
    RecordingReader,
    RECORDINGS_DIRECTORY
} from "./recording_format";
import type { EndRecord, RecordingHeader, RecordingRecord } from "./recording_format";
import type { RecordingFile } from "./recording_writer";

export const recordings_directory_of = (project_directory: string): string => join(project_directory, RECORDINGS_DIRECTORY);

export const recording_path_of = (project_directory: string, recording_id: string): string =>
    join(recordings_directory_of(project_directory), `${recording_id}${RECORDING_EXTENSION}`);

const sync_directory = async (directory: string): Promise<void> => {
    let handle;
    try {
        handle = await open(directory, "r");
    } catch (error: unknown) {
        // Windows cannot open a directory this way and does not need the step.
        if (process.platform === "win32") {
            return;
        }
        throw error;
    }
    try {
        await handle.sync();
    } finally {
        await handle.close();
    }
};

/** Creates the recording's file, never over an existing one, and makes its name durable. */
export const open_recording_file = async (path: string): Promise<RecordingFile> => {
    await mkdir(dirname(path), { recursive: true, mode: 0o700 });
    const handle = await open(path, "ax", 0o600);
    try {
        await sync_directory(dirname(path));
    } catch (error: unknown) {
        await handle.close().catch(() => undefined);
        throw error;
    }
    return {
        write: (text) => handle.appendFile(text, "utf8"),
        sync: () => handle.sync(),
        close: () => handle.close()
    };
};

/** The header line is at most this long: the dictionary text dominates it. */
const MAX_HEADER_BYTES = 8 * 1024 * 1024;
/** How much of the file's end is read for its end record. */
const TAIL_BYTES = 64 * 1024;

/** The first line, read in chunks up to its newline. */
const read_first_line = async (path: string): Promise<string> => {
    const handle = await open(path, "r");
    try {
        const chunks: Buffer[] = [];
        let total = 0;
        const buffer = Buffer.alloc(64 * 1024);
        for (;;) {
            const { bytesRead } = await handle.read(buffer, 0, buffer.length, total);
            if (bytesRead === 0) {
                break;
            }
            const chunk = Buffer.from(buffer.subarray(0, bytesRead));
            const newline = chunk.indexOf(0x0a);
            if (newline >= 0) {
                chunks.push(chunk.subarray(0, newline));
                return Buffer.concat(chunks).toString("utf8");
            }
            chunks.push(chunk);
            total += bytesRead;
            if (total > MAX_HEADER_BYTES) {
                break;
            }
        }
        throw new RecordingFormatError("the recording has no complete header");
    } finally {
        await handle.close();
    }
};

/** The file's last complete line, when it is an end record. */
const read_end_record = async (path: string, size: number): Promise<EndRecord | null> => {
    const handle = await open(path, "r");
    try {
        const length = Math.min(size, TAIL_BYTES);
        const buffer = Buffer.alloc(length);
        await handle.read(buffer, 0, length, size - length);
        const lines = buffer.toString("utf8").split("\n").filter((line) => line !== "");
        const last = lines.at(-1);
        if (last === undefined) {
            return null;
        }
        try {
            const record = parse_record(last, "the last line");
            return record.type === "end" ? record : null;
        } catch {
            return null;
        }
    } finally {
        await handle.close();
    }
};

export interface RecordingFileSummary {
    recording_id: string;
    path: string;
    bytes: number;
    /** Null when `problem` says why the header was refused. */
    header: RecordingHeader | null;
    /** The end record, when the file has one as its last complete line. */
    end: EndRecord | null;
    problem: string | null;
}

/** Every recording in the project, newest first, each with its header checked. */
export const list_recording_files = async (project_directory: string): Promise<RecordingFileSummary[]> => {
    const directory = recordings_directory_of(project_directory);
    let names: string[];
    try {
        names = await readdir(directory);
    } catch (error: unknown) {
        if ((error as NodeJS.ErrnoException).code === "ENOENT") {
            return [];
        }
        throw error;
    }
    const ids = names
        .filter((name) => name.endsWith(RECORDING_EXTENSION))
        .map((name) => basename(name, RECORDING_EXTENSION))
        .filter((id) => RECORDING_ID_PATTERN.test(id))
        .sort()
        .reverse();
    const summaries: RecordingFileSummary[] = [];
    for (const recording_id of ids) {
        const path = join(directory, `${recording_id}${RECORDING_EXTENSION}`);
        const bytes = (await stat(path)).size;
        let header: RecordingHeader | null = null;
        let problem: string | null = null;
        try {
            header = parse_header(await read_first_line(path));
        } catch (error: unknown) {
            problem = error instanceof Error ? error.message : String(error);
        }
        const end = header === null ? null : await read_end_record(path, bytes);
        summaries.push({ recording_id, path, bytes, header, end, problem });
    }
    return summaries;
};

/**
 * Streams one recording through a `RecordingReader`, a chunk at a time, so a file of any length
 * is never held whole: `on_records` gets each chunk's records once the header is read, and the
 * next chunk waits for it.
 */
export const scan_recording_file = async (
    path: string,
    on_records: (header: RecordingHeader, records: RecordingRecord[]) => Promise<void>
): Promise<{ header: RecordingHeader; torn_tail: boolean; ended: boolean; corrupt_lines: number }> => {
    let batch: RecordingRecord[] = [];
    const reader = new RecordingReader((record) => {
        batch.push(record);
    });
    const deliver = async (): Promise<void> => {
        const header = reader.header;
        if (header !== null) {
            const records = batch;
            batch = [];
            await on_records(header, records);
        }
    };
    const stream = createReadStream(path, { encoding: "utf8", highWaterMark: 256 * 1024 });
    try {
        for await (const chunk of stream) {
            reader.push(chunk as string);
            await deliver();
        }
    } finally {
        stream.destroy();
    }
    const header = reader.finish();
    await deliver();
    return { header, torn_tail: reader.torn_tail, ended: reader.ended, corrupt_lines: reader.corrupt_lines };
};

export interface CsvExport {
    csv_path: string;
    rows: number;
    columns: number;
    torn_tail: boolean;
    ended: boolean;
    /** Lines that did not read, left out of the CSV. */
    corrupt_lines: number;
}

/**
 * Writes the recording as CSV beside it (`<recording_id>.csv`). The CSV is written under a
 * temporary name and renamed into place whole, so a refused or failed export leaves no partial
 * file, and an earlier export is replaced only by a complete one.
 */
export const export_recording_csv = async (recording_path: string): Promise<CsvExport> => {
    const csv_path = `${recording_path.slice(0, -RECORDING_EXTENSION.length)}.csv`;
    const temp_path = `${csv_path}.${randomUUID()}.tmp`;
    const handle = await open(temp_path, "wx", 0o600);
    let csv: RecordingCsv | null = null;
    let scanned;
    try {
        scanned = await scan_recording_file(recording_path, async (header, records) => {
            let text = "";
            if (csv === null) {
                csv = new RecordingCsv(header);
                text = csv.header_row();
            }
            for (const record of records) {
                text += csv.row(record);
            }
            if (text !== "") {
                await handle.appendFile(text, "utf8");
            }
        });
        if (csv === null) {
            // A header and nothing else still exports its columns.
            csv = new RecordingCsv(scanned.header);
            await handle.appendFile(csv.header_row(), "utf8");
        }
        await handle.sync();
        await handle.close();
        await rename(temp_path, csv_path);
    } catch (error: unknown) {
        await handle.close().catch(() => undefined);
        await unlink(temp_path).catch(() => undefined);
        throw error;
    }
    const written: RecordingCsv = csv;
    return { csv_path, rows: written.rows, columns: written.columns.length, torn_tail: scanned.torn_tail, ended: scanned.ended, corrupt_lines: scanned.corrupt_lines };
};
