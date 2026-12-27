// SerialLink over a stand-in port: an open still in flight when the link is closed never leaves
// a port open with no owner.

import { afterEach, describe, expect, it, vi } from "vitest";

import { CLOSE_TIMEOUT_MS, SerialLink } from "./serial_link";
import type { SerialPortHandle } from "./serial_link";

/** A port whose open completes only when the test says so. */
class FakePort implements SerialPortHandle {
    // eslint-disable-next-line @typescript-eslint/naming-convention -- serialport's own property name
    isOpen = false;
    closes = 0;
    written: Buffer[] = [];
    /** A port of a device that hung: its close never calls back until `answer_close`. */
    hang_close = false;
    #complete_open: ((error: Error | null) => void) | null = null;
    #complete_close: ((error?: Error | null) => void) | null = null;
    #listeners = new Map<string, ((chunk?: Buffer) => void)[]>();

    on(event: string, listener: (chunk: Buffer) => void): this {
        const listeners = this.#listeners.get(event) ?? [];
        listeners.push(listener as (chunk?: Buffer) => void);
        this.#listeners.set(event, listeners);
        return this;
    }

    open(callback: (error: Error | null) => void): void {
        this.#complete_open = callback;
    }

    /** The operating system answers the open, now. */
    finish_open(error: Error | null = null): void {
        const callback = this.#complete_open;
        this.#complete_open = null;
        if (error === null) {
            this.isOpen = true;
        }
        callback?.(error);
    }

    write(data: Buffer, callback: (error: Error | null | undefined) => void): boolean {
        this.written.push(data);
        callback(null);
        return true;
    }

    drain(callback: (error: Error | null) => void): void {
        callback(null);
    }

    close(callback: (error?: Error | null) => void): void {
        this.closes += 1;
        if (this.hang_close) {
            this.#complete_close = callback;
            return;
        }
        this.isOpen = false;
        callback(null);
    }

    /** The hung close calls back at last, whenever the test says. */
    answer_close(): void {
        const callback = this.#complete_close;
        this.#complete_close = null;
        this.isOpen = false;
        callback?.(null);
    }

    emit(event: string, chunk?: Buffer): void {
        for (const listener of this.#listeners.get(event) ?? []) {
            listener(chunk);
        }
    }
}

const link_over = (): { link: SerialLink; ports: FakePort[] } => {
    const ports: FakePort[] = [];
    const link = new SerialLink("/dev/fake", () => {
        const port = new FakePort();
        ports.push(port);
        return port;
    });
    return { link, ports };
};

describe("a SerialLink closed while its open is in flight", () => {
    it("closes the port the late open completes, rejects the open, and publishes nothing", async () => {
        const { link, ports } = link_over();
        let lost = 0;
        link.set_handlers({ data: () => undefined, lost: () => (lost += 1) });
        const opening = link.open().catch((error: unknown) => error);
        await link.close();

        const [port] = ports;
        port!.finish_open();
        const outcome = await opening;
        expect(outcome).toBeInstanceOf(Error);
        expect((outcome as Error).message).toMatch(/closed while it was being opened/u);
        expect(port!.isOpen).toBe(false);
        expect(port!.closes).toBe(1);
        // The link holds no port: a write is refused, and nothing reaches the late port.
        await expect(link.write(Uint8Array.of(1))).rejects.toThrow(/not open/u);
        expect(port!.written).toHaveLength(0);
        // Its close is not a loss the session has to hear about.
        port!.emit("close");
        expect(lost).toBe(0);
    });

    it("closes nothing when the late open failed anyway", async () => {
        const { link, ports } = link_over();
        const opening = link.open().catch((error: unknown) => error);
        await link.close();
        ports[0]!.finish_open(new Error("busy"));
        expect(await opening).toBeInstanceOf(Error);
        expect(ports[0]!.closes).toBe(0);
    });

    it("keeps only the newest of two opens, and the older one's port is closed", async () => {
        const { link, ports } = link_over();
        const first = link.open().catch((error: unknown) => error);
        const second = link.open();
        ports[1]!.finish_open();
        await second;
        ports[0]!.finish_open();
        expect(await first).toBeInstanceOf(Error);
        expect(ports[0]!.isOpen).toBe(false);
        await link.write(Uint8Array.of(7));
        expect(ports[1]!.written).toHaveLength(1);
        expect(ports[0]!.written).toHaveLength(0);
    });

    it("opens, writes and hears data as before when nothing closes it", async () => {
        const { link, ports } = link_over();
        const heard: number[] = [];
        let lost = 0;
        link.set_handlers({ data: (chunk) => heard.push(...chunk), lost: () => (lost += 1) });
        const opening = link.open();
        ports[0]!.finish_open();
        await opening;
        await link.write(Uint8Array.of(1, 2));
        ports[0]!.emit("data", Buffer.from([9, 8]));
        expect(heard).toStrictEqual([9, 8]);
        ports[0]!.emit("close");
        expect(lost).toBe(1);
        await link.close();
    });
});

describe("a SerialLink whose port hangs its close", () => {
    afterEach(() => {
        vi.useRealTimers();
    });

    /** An open link over its first port, with a count of the losses the session heard. */
    const opened = async (): Promise<{ link: SerialLink; ports: FakePort[]; lost: () => number }> => {
        const { link, ports } = link_over();
        let lost = 0;
        link.set_handlers({ data: () => undefined, lost: () => (lost += 1) });
        const opening = link.open();
        ports[0]!.finish_open();
        await opening;
        return { link, ports, lost: () => lost };
    };

    it("gives the port up as lost after the bound, and a later open of the path works", async () => {
        vi.useFakeTimers();
        const { link, ports, lost } = await opened();
        ports[0]!.hang_close = true;
        let closed = false;
        const closing = link.close().then(() => (closed = true));

        await vi.advanceTimersByTimeAsync(CLOSE_TIMEOUT_MS - 1);
        expect(closed).toBe(false);
        await vi.advanceTimersByTimeAsync(1);
        await closing;
        expect(closed).toBe(true);
        expect(CLOSE_TIMEOUT_MS).toBeGreaterThanOrEqual(1000);
        expect(CLOSE_TIMEOUT_MS).toBeLessThanOrEqual(5000);
        await expect(link.write(Uint8Array.of(1))).rejects.toThrow(/not open/u);

        // The same path again: a new port, which opens and carries the writes.
        const reopening = link.open();
        ports[1]!.finish_open();
        await reopening;
        await link.write(Uint8Array.of(2));
        expect(ports[1]!.written).toHaveLength(1);
        expect(ports[0]!.written).toHaveLength(0);
        // The lost port's own events change nothing.
        ports[0]!.emit("close");
        ports[0]!.emit("error");
        expect(lost()).toBe(0);
        expect(vi.getTimerCount()).toBe(0);
    });

    it("ignores a close callback that arrives after the bound, even once the path is open again", async () => {
        vi.useFakeTimers();
        const heard: number[] = [];
        const { link, ports, lost } = await opened();
        link.set_handlers({ data: (chunk) => heard.push(...chunk), lost: () => undefined });
        ports[0]!.hang_close = true;
        const closing = link.close();
        await vi.advanceTimersByTimeAsync(CLOSE_TIMEOUT_MS);
        await closing;

        const reopening = link.open();
        ports[1]!.finish_open();
        await reopening;
        ports[0]!.answer_close();
        ports[0]!.emit("data", Buffer.from([5]));
        ports[0]!.emit("close");
        await link.write(Uint8Array.of(3));
        ports[1]!.emit("data", Buffer.from([6]));
        expect(ports[1]!.written).toHaveLength(1);
        expect(heard).toStrictEqual([6]);
        expect(lost()).toBe(0);
    });

    it("fails a later open of the path cleanly when the operating system still holds it", async () => {
        vi.useFakeTimers();
        const { link, ports } = await opened();
        ports[0]!.hang_close = true;
        const closing = link.close();
        await vi.advanceTimersByTimeAsync(CLOSE_TIMEOUT_MS);
        await closing;

        const reopening = link.open().catch((error: unknown) => error);
        ports[1]!.finish_open(new Error("Resource busy"));
        const outcome = await reopening;
        expect(outcome).toBeInstanceOf(Error);
        expect((outcome as Error).message).toBe("Resource busy");
        await expect(link.write(Uint8Array.of(4))).rejects.toThrow(/not open/u);
        // And once the OS lets go, the path opens again.
        const third = link.open();
        ports[2]!.finish_open();
        await third;
        await link.write(Uint8Array.of(5));
        expect(ports[2]!.written).toHaveLength(1);
    });

    it("resolves as soon as a close that answers in time does, and leaves no timer", async () => {
        vi.useFakeTimers();
        const { link, ports } = await opened();
        ports[0]!.hang_close = true;
        let closed = false;
        const closing = link.close().then(() => (closed = true));
        await vi.advanceTimersByTimeAsync(100);
        ports[0]!.answer_close();
        await closing;
        expect(closed).toBe(true);
        expect(vi.getTimerCount()).toBe(0);
    });
});
