// A cancel that comes while the install's port is still opening: the port the open completes
// afterwards is closed, never kept by nobody. `InstallLink` over a real `SerialLink`, with only the
// serial port itself stood in for.

import { describe, expect, it } from "vitest";

import { SerialLink } from "../provisioning/serial_link";
import type { SerialPortHandle } from "../provisioning/serial_link";
import { InstallCancelledError, InstallLink } from "./install_link";

/** A port whose open completes only when the test says so. */
class SlowPort implements SerialPortHandle {
    // eslint-disable-next-line @typescript-eslint/naming-convention -- serialport's own property name
    isOpen = false;
    closes = 0;
    #complete_open: ((error: Error | null) => void) | null = null;

    on(): this {
        return this;
    }

    open(callback: (error: Error | null) => void): void {
        this.#complete_open = callback;
    }

    finish_open(): void {
        this.isOpen = true;
        this.#complete_open?.(null);
    }

    write(_data: Buffer, callback: (error: Error | null | undefined) => void): boolean {
        callback(null);
        return true;
    }

    drain(callback: (error: Error | null) => void): void {
        callback(null);
    }

    close(callback: (error?: Error | null) => void): void {
        this.closes += 1;
        this.isOpen = false;
        callback(null);
    }
}

describe("an install cancelled while its port opens", () => {
    it("closes the port the late open completes, and refuses the open", async () => {
        const ports: SlowPort[] = [];
        const link = new InstallLink(new SerialLink("/dev/gauge", () => {
            const port = new SlowPort();
            ports.push(port);
            return port;
        }), () => undefined);
        let lost = 0;
        link.set_handlers({ data: () => undefined, lost: () => (lost += 1) });

        const opening = link.open().catch((error: unknown) => error);
        await link.cancel();
        ports[0]?.finish_open();

        expect(await opening).toBeInstanceOf(Error);
        expect(ports[0]?.isOpen).toBe(false);
        expect(ports[0]?.closes).toBe(1);
        expect(lost).toBe(1);
        // Nothing opens or writes through the link after the cancel.
        await expect(link.open()).rejects.toBeInstanceOf(InstallCancelledError);
        await expect(link.write(Uint8Array.of(0))).rejects.toBeInstanceOf(InstallCancelledError);
        expect(ports).toHaveLength(1);
    });
});
