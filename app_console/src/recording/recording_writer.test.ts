// The recording writer: line order, the fsync cadence on an injected clock, the bounded queue,
// and a storage error ending it cleanly.

import { describe, expect, it } from "vitest";

import { RecordingWriter } from "./recording_writer";
import type { RecordingClock, RecordingFile } from "./recording_writer";

/** A clock that moves only when the test says, running due timers in order. */
class FakeClock implements RecordingClock {
    now = 0;
    #timers: { at: number; run: () => void; cancelled: boolean }[] = [];

    monotonic_ms(): number {
        return this.now;
    }

    wall_ms(): number {
        return Date.UTC(2026, 11, 24, 15, 30, 12) + this.now;
    }

    set_timer(run: () => void, ms: number): () => void {
        const timer = { at: this.now + ms, run, cancelled: false };
        this.#timers.push(timer);
        return () => {
            timer.cancelled = true;
        };
    }

    /** Moves to `to`, firing every timer due on the way at its own time. */
    async advance(to: number): Promise<void> {
        for (;;) {
            const due = this.#timers
                .filter((timer) => !timer.cancelled && timer.at <= to)
                .sort((left, right) => left.at - right.at)[0];
            if (due === undefined) {
                break;
            }
            due.cancelled = true;
            this.now = due.at;
            due.run();
            await settle();
        }
        this.now = to;
        await settle();
    }
}

const settle = async (): Promise<void> => {
    for (let turn = 0; turn < 5; turn += 1) {
        await new Promise((done) => setImmediate(done));
    }
};

class FakeFile implements RecordingFile {
    writes: { at: number; text: string }[] = [];
    syncs: number[] = [];
    closed = false;
    fail_write_after: number | null = null;
    /** While set, a write waits for the test to call it. */
    hold: (() => void) | null = null;
    holding = false;

    constructor(private readonly clock: FakeClock) {}

    async write(text: string): Promise<void> {
        if (this.fail_write_after !== null && this.writes.length >= this.fail_write_after) {
            throw new Error("ENOSPC: no space left on device");
        }
        if (this.holding) {
            await new Promise<void>((release) => {
                this.hold = release;
            });
        }
        this.writes.push({ at: this.clock.now, text });
    }

    sync(): Promise<void> {
        this.syncs.push(this.clock.now);
        return Promise.resolve();
    }

    close(): Promise<void> {
        this.closed = true;
        return Promise.resolve();
    }

    get text(): string {
        return this.writes.map((write) => write.text).join("");
    }
}

const setup = (options: { max_queued_lines?: number } = {}): { clock: FakeClock; file: FakeFile; writer: RecordingWriter; errors: Error[] } => {
    const clock = new FakeClock();
    const file = new FakeFile(clock);
    const errors: Error[] = [];
    const writer = new RecordingWriter({
        file,
        clock,
        sync_interval_ms: 1000,
        ...(options.max_queued_lines === undefined ? {} : { max_queued_lines: options.max_queued_lines }),
        on_error: (error) => {
            errors.push(error);
        }
    });
    return { clock, file, writer, errors };
};

describe("the recording writer", () => {
    it("writes lines in the order they came", async () => {
        const { file, writer } = setup();
        for (let index = 0; index < 50; index += 1) {
            writer.append(`line ${String(index)}\n`, true);
        }
        await writer.close();
        expect(file.text).toBe(Array.from({ length: 50 }, (_, index) => `line ${String(index)}\n`).join(""));
        expect(file.closed).toBe(true);
        expect(writer.bytes_written).toBe(Buffer.byteLength(file.text));
    });

    it("fsyncs whatever reached the file within a second of it, and not on every write", async () => {
        const { clock, file, writer } = setup();
        // An event every 50 ms for five seconds, then silence.
        for (let at = 0; at < 5000; at += 50) {
            await clock.advance(at);
            writer.append(`event at ${String(at)}\n`, true);
            await settle();
        }
        await clock.advance(8000);

        expect(file.writes.length).toBeGreaterThan(90);
        // Every write is on disk within the second, the last one included, with no write left
        // waiting once the timer has had its turn.
        for (const write of file.writes) {
            const synced = file.syncs.find((at) => at >= write.at);
            expect(synced, `the write at ${String(write.at)} ms`).toBeDefined();
            expect((synced ?? Infinity) - write.at).toBeLessThanOrEqual(1000);
        }
        // About one fsync a second, not one per event.
        expect(file.syncs.length).toBeGreaterThanOrEqual(5);
        expect(file.syncs.length).toBeLessThanOrEqual(7);
        expect(writer.syncs).toBe(file.syncs.length);
    });

    it("fsyncs a lone line once its second is up, with no further write to prompt it", async () => {
        const { clock, file, writer } = setup();
        await clock.advance(200);
        writer.append("only line\n", true);
        await settle();
        expect(file.writes).toHaveLength(1);
        expect(file.syncs).toEqual([]);
        await clock.advance(999);
        expect(file.syncs).toEqual([]);
        await clock.advance(1000);
        expect(file.syncs).toEqual([1000]);
        // Nothing new written: nothing more to sync.
        await clock.advance(5000);
        expect(file.syncs).toEqual([1000]);
    });

    it("fsyncs at once on flush and on close", async () => {
        const { clock, file, writer } = setup();
        await clock.advance(10);
        writer.append("header\n", false);
        await writer.flush();
        expect(file.syncs).toEqual([10]);
        writer.append("end\n", false);
        await writer.close();
        expect(file.syncs).toEqual([10, 10]);
        expect(writer.append("after close\n", false)).toBe(false);
    });

    it("drops an event the full queue cannot take, but never the operator's records", async () => {
        const { file, writer } = setup({ max_queued_lines: 3 });
        file.holding = true;
        expect(writer.append("a\n", true)).toBe(true);
        await settle();
        // "a" is at the disk; three may wait behind it.
        expect(writer.append("b\n", true)).toBe(true);
        expect(writer.append("c\n", true)).toBe(true);
        expect(writer.append("d\n", true)).toBe(true);
        expect(writer.append("e\n", true)).toBe(false);
        expect(writer.append("marker\n", false)).toBe(true);
        file.holding = false;
        file.hold?.();
        await writer.close();
        expect(file.text).toBe("a\nb\nc\nd\nmarker\n");
    });

    it("stops at the first storage error, says so once, and keeps what reached the file", async () => {
        const { file, writer, errors } = setup();
        file.fail_write_after = 1;
        writer.append("header\n", false);
        await writer.flush();
        writer.append("event 1\n", true);
        await settle();
        writer.append("event 2\n", true);
        await settle();
        expect(errors.map((error) => error.message)).toEqual(["ENOSPC: no space left on device"]);
        expect(writer.error?.message).toContain("ENOSPC");
        expect(writer.append("event 3\n", true)).toBe(false);
        await expect(writer.flush()).rejects.toThrow("ENOSPC");
        await writer.close();
        expect(file.text).toBe("header\n");
        expect(file.closed).toBe(true);
    });
});
