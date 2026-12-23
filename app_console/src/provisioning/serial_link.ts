// A `DeviceLink` over a real serial port.
//
// Works against a Hub's or Gauge's USB CDC-ACM port and, unchanged, against the pseudo-terminal
// of the host device simulator. Baud rate is meaningless on USB CDC and a PTY but serialport
// requires one.

import { SerialPort } from "serialport";

import type { DeviceLink, LinkHandlers } from "./provision_session";

const BAUD_RATE = 115200;

export class SerialLink implements DeviceLink {
    readonly #path: string;
    #port: SerialPort | null = null;
    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };

    constructor(path: string) {
        this.#path = path;
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
    }

    open(): Promise<void> {
        return new Promise((resolve, reject) => {
            const port = new SerialPort({ path: this.#path, baudRate: BAUD_RATE, autoOpen: false });
            port.on("data", (chunk: Buffer) => {
                this.#handlers.data(Uint8Array.from(chunk));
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
        const port = this.#port;
        this.#port = null;
        if (port === null || !port.isOpen) {
            return Promise.resolve();
        }
        return new Promise((resolve) => {
            port.close(() => {
                resolve();
            });
        });
    }
}
