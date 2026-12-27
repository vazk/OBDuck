// A `DeviceLink` over a real serial port.
//
// Works against a Hub's or Gauge's USB CDC-ACM port and, unchanged, against the pseudo-terminal
// of the host device simulator. Baud rate is meaningless on USB CDC and a PTY but serialport
// requires one.
//
// An open is asynchronous, and the caller may let go before it completes: a cancel closes the
// link while the open is in flight, and a session that stopped waiting for a hung open closes it
// before it tries again. Each open and close starts a new generation. An open whose callback
// arrives after its generation was superseded closes the port it opened instead of publishing it,
// and rejects, so no port is left open with no owner.
//
// A close is bounded too. A USB device that hangs can hang its port's close, so after
// `CLOSE_TIMEOUT_MS` the link gives the port up as lost: the close resolves, the link already
// holds no reference to it, and its late callback, close or data changes nothing. A later open of
// the same path makes a new port, which opens or fails as the operating system answers.

import { SerialPort } from "serialport";

import type { DeviceLink, LinkHandlers } from "./provision_session";

const BAUD_RATE = 115200;

/** How long a close waits for the port's callback before it gives the port up as lost. */
export const CLOSE_TIMEOUT_MS = 2000;

/** The part of a `SerialPort` this link uses, so a test can stand in for the port. */
export interface SerialPortHandle {
    readonly isOpen: boolean;
    on(event: "data", listener: (chunk: Buffer) => void): unknown;
    on(event: "close" | "error", listener: () => void): unknown;
    open(callback: (error: Error | null) => void): void;
    write(data: Buffer, callback: (error: Error | null | undefined) => void): unknown;
    drain(callback: (error: Error | null) => void): void;
    close(callback: (error?: Error | null) => void): void;
}

export type SerialPortFactory = (path: string) => SerialPortHandle;

const open_serial_port: SerialPortFactory = (path) => new SerialPort({ path, baudRate: BAUD_RATE, autoOpen: false });

export class SerialLink implements DeviceLink {
    readonly #path: string;
    readonly #make_port: SerialPortFactory;
    #port: SerialPortHandle | null = null;
    /** Bumped by every open and close: an open completes only in the generation it began. */
    #generation = 0;
    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };

    constructor(path: string, make_port: SerialPortFactory = open_serial_port) {
        this.#path = path;
        this.#make_port = make_port;
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
    }

    open(): Promise<void> {
        this.#generation += 1;
        const generation = this.#generation;
        return new Promise((resolve, reject) => {
            const port = this.#make_port(this.#path);
            port.on("data", (chunk: Buffer) => {
                if (this.#port === port) {
                    this.#handlers.data(Uint8Array.from(chunk));
                }
            });
            port.on("close", () => {
                // Only a loss the session did not ask for. close() removes this port first.
                if (this.#port === port) {
                    this.#port = null;
                    this.#handlers.lost();
                }
            });
            port.on("error", () => {
                if (this.#port === port) {
                    this.#port = null;
                    this.#handlers.lost();
                }
            });
            port.open((error) => {
                if (generation !== this.#generation) {
                    // The link was closed, or opened again, while this open was in flight: nobody
                    // owns this port any more.
                    if (!error && port.isOpen) {
                        port.close(() => undefined);
                    }
                    reject(new Error("the port was closed while it was being opened"));
                    return;
                }
                if (error) {
                    reject(error);
                    return;
                }
                this.#port = port;
                resolve();
            });
        });
    }

    write(bytes: Uint8Array): Promise<void> {
        return new Promise((resolve, reject) => {
            const port = this.#port;
            if (port === null) {
                reject(new Error("the port is not open"));
                return;
            }
            port.write(Buffer.from(bytes), (error) => {
                if (error) {
                    reject(error);
                    return;
                }
                port.drain((drain_error) => {
                    if (drain_error) {
                        reject(drain_error);
                        return;
                    }
                    resolve();
                });
            });
        });
    }

    close(): Promise<void> {
        // An open still in flight is superseded: its callback closes what it opened.
        this.#generation += 1;
        const port = this.#port;
        this.#port = null;
        if (port === null || !port.isOpen) {
            return Promise.resolve();
        }
        return new Promise((resolve) => {
            let settled = false;
            const give_up = setTimeout(() => {
                // The port hung its close: it is lost, and nobody waits for it any longer.
                settled = true;
                resolve();
            }, CLOSE_TIMEOUT_MS);
            port.close(() => {
                if (settled) {
                    return;
                }
                settled = true;
                clearTimeout(give_up);
                resolve();
            });
        });
    }
}
