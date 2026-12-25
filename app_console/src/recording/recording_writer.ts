// Appends a recording's lines in order and flushes them to disk at least once a second (D-095).
//
// A line is queued at once and written by one pump, so lines stay in arrival order and a slow
// disk never blocks the live view that feeds them. After a write, the file is fsynced when the
// last fsync is `sync_interval_ms` old; otherwise a timer fsyncs it when it will be. Whatever was
// written is therefore on disk within `sync_interval_ms` of reaching the file, and a power cut on
// the laptop loses at most that much.
//
// The queue is bounded. An event that would overflow it is not queued, and the caller counts it
// as the Console's own drop: never invented, never silently lost. Records the operator made (the
// header, a marker, the end) are never dropped.
//
// The first write or fsync that fails ends the writer: nothing more is written, `on_error` is told
// once, and the file keeps what reached it before. The clock and the timer are injected, so the
// cadence is tested without waiting.

/** What the writer needs of the file. `open_recording_file` is the real one. */
export interface RecordingFile {
    /** Appends all of `text`. */
    write(text: string): Promise<void>;
    /** fsync. */
    sync(): Promise<void>;
    close(): Promise<void>;
}

/** The main process's monotonic clock and a one-shot timer; a test gives its own. */
export interface RecordingClock {
    monotonic_ms(): number;
    /** Wall clock, ms since the Unix epoch. */
    wall_ms(): number;
    /** Runs `run` once after `ms`; the answer cancels it. */
    set_timer(run: () => void, ms: number): () => void;
}

export const system_recording_clock: RecordingClock = {
    monotonic_ms: () => performance.now(),
    wall_ms: () => Date.now(),
    set_timer: (run, ms) => {
        const timer = setTimeout(run, ms);
        return () => {
            clearTimeout(timer);
        };
    }
};

/** At most this long between a line reaching the file and an fsync, ms (D-095). */
export const RECORDING_SYNC_INTERVAL_MS = 1000;
/** Lines that may wait for the disk before an event is dropped instead. */
export const RECORDING_MAX_QUEUED_LINES = 4096;

export interface RecordingWriterOptions {
    file: RecordingFile;
    clock: RecordingClock;
    sync_interval_ms?: number;
    max_queued_lines?: number;
    /** The first storage failure, once. */
    on_error: (error: Error) => void;
}

export class RecordingWriter {
    readonly #file: RecordingFile;
    readonly #clock: RecordingClock;
    readonly #sync_interval_ms: number;
    readonly #max_queued_lines: number;
    readonly #on_error: (error: Error) => void;
    #queue: string[] = [];
    #running = false;
    /** Written since the last fsync. */
    #dirty = false;
    /** An fsync is owed now, whatever the cadence says: a flush or the timer asked. */
    #sync_due = false;
    #last_sync_ms: number;
    #cancel_timer: (() => void) | null = null;
    #error: Error | null = null;
    #closed = false;
    #bytes_written = 0;
    #syncs = 0;
    #idle_waiters: (() => void)[] = [];

    constructor(options: RecordingWriterOptions) {
        this.#file = options.file;
        this.#clock = options.clock;
        this.#sync_interval_ms = options.sync_interval_ms ?? RECORDING_SYNC_INTERVAL_MS;
        this.#max_queued_lines = options.max_queued_lines ?? RECORDING_MAX_QUEUED_LINES;
        this.#on_error = options.on_error;
        this.#last_sync_ms = this.#clock.monotonic_ms();
    }

    /** The failure that ended the writer, or null. */
    get error(): Error | null {
        return this.#error;
    }

    get bytes_written(): number {
        return this.#bytes_written;
    }

    /** fsyncs done, for a test of the cadence. */
    get syncs(): number {
        return this.#syncs;
    }

    /**
     * Queues one line. A `droppable` line (an event) is refused when the queue is full; every
     * line is refused once the writer failed or closed. The answer says whether it was queued.
     */
    append(line: string, droppable: boolean): boolean {
        if (this.#error !== null || this.#closed) {
            return false;
        }
        if (droppable && this.#queue.length >= this.#max_queued_lines) {
            return false;
        }
        this.#queue.push(line);
        this.#kick();
        return true;
    }

    /** Writes everything queued and fsyncs it. Rejects with the storage error, if one came. */
    async flush(): Promise<void> {
        if (this.#error === null && !this.#closed) {
            this.#sync_due = true;
            this.#kick();
        }
        await this.#idle();
        if (this.#error !== null) {
            throw this.#error;
        }
    }

    /** Writes and fsyncs what is queued, then closes the file. Never rejects. */
    async close(): Promise<void> {
        if (this.#closed) {
            return;
        }
        try {
            await this.flush();
        } catch {
            // Already reported through on_error; closing is still owed.
        }
        this.#closed = true;
        this.#cancel();
        await this.#file.close().catch(() => undefined);
    }

    #kick(): void {
        if (this.#running || this.#error !== null) {
            return;
        }
        this.#running = true;
        void this.#run();
    }

    async #run(): Promise<void> {
        try {
            while (this.#error === null && (this.#queue.length > 0 || (this.#sync_due && this.#dirty))) {
                if (this.#queue.length > 0) {
                    const batch = this.#queue.join("");
                    this.#queue = [];
                    await this.#file.write(batch);
                    this.#bytes_written += Buffer.byteLength(batch, "utf8");
                    this.#dirty = true;
                }
                const now = this.#clock.monotonic_ms();
                if (this.#dirty && (this.#sync_due || now - this.#last_sync_ms >= this.#sync_interval_ms)) {
                    this.#sync_due = false;
                    this.#dirty = false;
                    this.#cancel();
                    await this.#file.sync();
                    this.#syncs += 1;
                    this.#last_sync_ms = this.#clock.monotonic_ms();
                }
            }
            this.#sync_due = false;
        } catch (error: unknown) {
            this.#fail(error instanceof Error ? error : new Error(String(error)));
        } finally {
            this.#running = false;
        }
        if (this.#error === null && this.#dirty && this.#cancel_timer === null) {
            // Written but not yet on disk: fsync it no later than the cadence allows.
            const wait = Math.max(0, this.#sync_interval_ms - (this.#clock.monotonic_ms() - this.#last_sync_ms));
            this.#cancel_timer = this.#clock.set_timer(() => {
                this.#cancel_timer = null;
                this.#sync_due = true;
                this.#kick();
            }, wait);
        }
        const waiters = this.#idle_waiters;
        this.#idle_waiters = [];
        for (const wake of waiters) {
            wake();
        }
    }

    #idle(): Promise<void> {
        if (!this.#running) {
            return Promise.resolve();
        }
        return new Promise((wake) => {
            this.#idle_waiters.push(wake);
        });
    }

    #cancel(): void {
        this.#cancel_timer?.();
        this.#cancel_timer = null;
    }

    #fail(error: Error): void {
        if (this.#error !== null) {
            return;
        }
        this.#error = error;
        this.#queue = [];
        this.#cancel();
        this.#on_error(error);
    }
}
