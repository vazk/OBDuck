// One product-protocol connection to a device's Console interface, shared by everything the main
// process does with that device at runtime: a live view's subscription and the Hub's commands.
//
// Why one connection and not two: a port opens once, and the Hub's subscription and its Hello
// gate are per connection. A live view and a command on the same Hub therefore share this one,
// each through a `ConnectionLease`. Requests go out one at a time, in order, because the device
// advertises how many it takes pipelined and one is the default; telemetry events go to every
// lease that listens.
//
// Why one `UsbClient` for as long as the project is open, across cable bumps and idle closes:
// the client holds what must outlive a connection. The Hub's boot nonce, learned from a zero-nonce
// `GetStatus` and forgotten on a `WRONG_STATE` that names it (`commands.ts`), and an
// `ExecuteCommand` a reconnect cut off, which docs/17 and D-082 let be retried with the same
// request ID and the same bytes inside one Hub boot. A new connection to the port is
// `connection_reset()`, never a new client.
//
// A command's retries are the client's recorded bytes, never a re-encoding: after a timeout the
// pending request's record goes out again, and after a reconnect the interrupted one does. A
// different payload never goes out under an old ID. After `command_attempts` sends without an
// answer the request is abandoned and the caller is told it may or may not have run, which is
// safe to say because every command sets a state (D-064).
//
// Closing the project shuts the connection down for good (`shut_down()`), unlike the close when
// the last lease is given back. Nothing then opens the port again: a command cut off by it is not
// resent and is reported as possibly run, and any connect that comes later, a reconnect or a
// command, is refused with `ConnectionClosedError`.
//
// Nothing here knows what a project is. `console_service.ts` decides which device a connection
// may talk to and what a refusal means; this module moves records.

import { UsbClient } from "../protocol/usb_client";
import type { CommandDraft, ResponseArrival } from "../protocol/usb_client";
import {
    encode_hello_request,
    encode_subscribe_telemetry_request,
    encode_unsubscribe_telemetry_request
} from "../protocol/messages";
import type { HelloResponse, SubscribeTelemetryResponse, TelemetryEvent } from "../protocol/messages";
import { DELIMITER, MESSAGE_TYPE, PROTOCOL_MAJOR, PROTOCOL_MINOR } from "../protocol/usb_constants";
import {
    CONSOLE_VERSION,
    LinkLostError,
    NotProductPortError,
    read_hello_answer,
    read_subscribe_answer,
    read_unsubscribe_answer,
    VersionMismatchError
} from "../provisioning/provision_session";
import type { DeviceLink } from "../provisioning/provision_session";
import { classify_slcan_reply, SLCAN_VERSION_QUERY } from "../serial/slcan_identification";

export interface ConnectionOptions {
    /** How long one request waits for its answer. */
    request_timeout_ms: number;
    /** Attempts to open a port that has gone away, and the pause between them. */
    reconnect_attempts: number;
    reconnect_delay_ms: number;
    /** How long the SLCAN probe waits before concluding the port is the product interface. */
    slcan_probe_ms: number;
    /** Null: the client's own, the platform CSPRNG (D-064). A test injects one. */
    random_request_id: (() => number) | null;
    /** D-084: the open project's Console ID, the `sender_id` of every `ExecuteCommand`. */
    sender_id: Uint8Array | null;
    /** How many times one `ExecuteCommand`'s bytes go out before the Console gives up. */
    command_attempts: number;
}

export const DEFAULT_CONNECTION_OPTIONS: ConnectionOptions = {
    request_timeout_ms: 3000,
    reconnect_attempts: 10,
    reconnect_delay_ms: 500,
    slcan_probe_ms: 300,
    random_request_id: null,
    sender_id: null,
    command_attempts: 3
};

/** No answer to an `ExecuteCommand` after every attempt. It may have run. */
export class CommandUnansweredError extends Error {
    readonly request_id: number;
    readonly attempts: number;

    constructor(what: string, request_id: number, attempts: number, last: string) {
        super(
            `${what} had no answer after ${String(attempts)} attempt(s) with the same request ID ` +
                `(${last}); the Hub may or may not have run it`
        );
        this.request_id = request_id;
        this.attempts = attempts;
    }
}

/** The client refused to build the command: nothing was sent. */
export class CommandNotSentError extends Error {}

/**
 * The connection was shut down with its project. A lost link, so it is reported as one, but no
 * caller reconnects on it: nothing opens the port again.
 */
export class ConnectionClosedError extends LinkLostError {}

/** A request outlived its timeout on a link that is still up. */
class AnswerTimeoutError extends LinkLostError {}

export interface CommandExchange {
    arrival: ResponseArrival;
    request_id: number;
    /** How many times the same bytes went out. */
    attempts: number;
}

interface Waiter {
    resolve: (arrival: ResponseArrival) => void;
    reject: (error: Error) => void;
}

const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

/**
 * One holder's share of a connection. A lease holds the port from `lease()` to `release()`, so
 * provisioning and discovery leave it alone in between, including while the link is down and a
 * live view waits to reconnect.
 */
export class ConnectionLease {
    readonly #connection: DeviceConnection;
    #released = false;
    telemetry_handler: ((event: TelemetryEvent) => void) | null = null;
    lost_handler: (() => void) | null = null;

    constructor(connection: DeviceConnection) {
        this.#connection = connection;
    }

    get connection(): DeviceConnection {
        return this.#connection;
    }

    get device(): HelloResponse | null {
        return this.#connection.device;
    }

    connect(): Promise<HelloResponse> {
        if (this.#released) {
            return Promise.reject(new Error("this lease was released"));
        }
        return this.#connection.connect();
    }

    on_telemetry(handler: ((event: TelemetryEvent) => void) | null): void {
        this.telemetry_handler = handler;
    }

    on_link_lost(handler: (() => void) | null): void {
        this.lost_handler = handler;
    }

    async subscribe_telemetry(requested_hz: number, expected_dictionary_sha256: Uint8Array): Promise<SubscribeTelemetryResponse> {
        const arrival = await this.#connection.exchange(
            MESSAGE_TYPE.SUBSCRIBE_TELEMETRY,
            encode_subscribe_telemetry_request({ requested_hz, expected_dictionary_sha256 }),
            "SubscribeTelemetry"
        );
        return read_subscribe_answer(arrival.payload);
    }

    async unsubscribe_telemetry(): Promise<void> {
        const arrival = await this.#connection.exchange(
            MESSAGE_TYPE.UNSUBSCRIBE_TELEMETRY,
            encode_unsubscribe_telemetry_request(),
            "UnsubscribeTelemetry"
        );
        read_unsubscribe_answer(arrival.payload);
    }

    /** Gives the port back. The link closes when no other lease holds it. */
    async release(): Promise<void> {
        if (this.#released) {
            return;
        }
        this.#released = true;
        this.telemetry_handler = null;
        this.lost_handler = null;
        await this.#connection.release(this);
    }
}

export class DeviceConnection {
    readonly #link: DeviceLink;
    readonly #options: ConnectionOptions;
    readonly #client: UsbClient;
    readonly #leases = new Set<ConnectionLease>();
    readonly #waiters = new Map<number, Waiter>();
    #hello: HelloResponse | null = null;
    #connecting: Promise<HelloResponse> | null = null;
    #probe_bytes: number[] | null = null;
    #queue: Promise<void> = Promise.resolve();
    /** Shut down with the project: nothing opens the port again. */
    #shut_down = false;

    constructor(link: DeviceLink, options: Partial<ConnectionOptions> = {}) {
        this.#link = link;
        this.#options = { ...DEFAULT_CONNECTION_OPTIONS, ...options };
        const random_request_id = this.#options.random_request_id;
        this.#client = new UsbClient(
            random_request_id === null
                ? { request_timeout_ms: this.#options.request_timeout_ms, sender_id: this.#options.sender_id }
                : { request_timeout_ms: this.#options.request_timeout_ms, sender_id: this.#options.sender_id, random_request_id }
        );
    }

    /** Some lease holds the port. */
    get in_use(): boolean {
        return this.#leases.size > 0;
    }

    /** The device the current connection's Hello negotiated with; null while not connected. */
    get device(): HelloResponse | null {
        return this.#hello;
    }

    /** The Hub's boot nonce as the client last learned it, or null. A copy. */
    get boot_nonce(): Uint8Array | null {
        return this.#client.boot_nonce;
    }

    lease(): ConnectionLease {
        const lease = new ConnectionLease(this);
        this.#leases.add(lease);
        return lease;
    }

    async release(lease: ConnectionLease): Promise<void> {
        this.#leases.delete(lease);
        if (this.#leases.size === 0) {
            await this.close();
        }
    }

    /** Connected, or connects: one SLCAN probe and one Hello however many callers ask at once. */
    connect(): Promise<HelloResponse> {
        if (this.#shut_down) {
            return Promise.reject(new ConnectionClosedError("the project was closed, so the port is not opened again"));
        }
        if (this.#hello !== null) {
            return Promise.resolve(this.#hello);
        }
        if (this.#connecting === null) {
            this.#connecting = this.#open_and_hello().finally(() => {
                this.#connecting = null;
            });
        }
        return this.#connecting;
    }

    /** Closes the link. The client, and with it the nonce and any interrupted command, stays. */
    async close(): Promise<void> {
        this.#hello = null;
        this.#fail_waiters(new LinkLostError("the connection was closed"));
        await this.#link.close().catch(() => undefined);
    }

    /** Closes the link for good, as the project closes: no reconnect, no resend, no new lease. */
    async shut_down(): Promise<void> {
        this.#shut_down = true;
        await this.close();
    }

    /** One ordinary request and its answer, after every request before it. */
    exchange(message_type: number, payload: Uint8Array, what: string): Promise<ResponseArrival> {
        return this.#serialized(async () => {
            await this.connect();
            const outbound = this.#client.begin_request(message_type, payload);
            if (!outbound.ok) {
                throw new Error(`${what} could not be sent: ${outbound.reason}`);
            }
            try {
                return await this.#send_and_wait(outbound.request_id, outbound.record, what);
            } catch (error: unknown) {
                // A request that will never be answered must not hold the pipelining slot.
                this.#client.abandon_request(outbound.request_id);
                throw error;
            }
        });
    }

    /**
     * One `ExecuteCommand`, resent as the same bytes until it is answered or `command_attempts`
     * sends have gone unanswered. A timeout resends on the same connection; a lost link is
     * reconnected first, and the client hands back the bytes the reconnect interrupted.
     */
    execute(draft: CommandDraft, what: string): Promise<CommandExchange> {
        return this.#serialized(async () => {
            await this.connect();
            const outbound = this.#client.begin_execute_command(draft);
            if (!outbound.ok) {
                throw new CommandNotSentError(`${what} was not sent: ${outbound.reason}`);
            }
            const request_id = outbound.request_id;
            let record = outbound.record;
            let last = "no attempt";
            let sent = 0;
            for (let attempt = 1; attempt <= this.#options.command_attempts; attempt += 1) {
                try {
                    if (attempt > 1) {
                        await this.connect();
                        const again = this.#client.retry_request(request_id);
                        if (again === null) {
                            throw new CommandUnansweredError(what, request_id, attempt - 1, "the client no longer holds it");
                        }
                        record = again;
                    }
                    sent += 1;
                    const arrival = await this.#send_and_wait(request_id, record, what);
                    return { arrival, request_id, attempts: attempt };
                } catch (error: unknown) {
                    if (!(error instanceof LinkLostError)) {
                        this.#client.abandon_request(request_id);
                        throw error;
                    }
                    if (this.#shut_down) {
                        // The bytes went out at least once; whether they ran, nobody will learn.
                        this.#client.abandon_request(request_id);
                        throw new CommandUnansweredError(what, request_id, sent, "the project was closed");
                    }
                    last = error.message;
                }
            }
            this.#client.abandon_request(request_id);
            throw new CommandUnansweredError(what, request_id, this.#options.command_attempts, last);
        });
    }

    // --- internals -----------------------------------------------------------------------------

    #serialized<T>(work: () => Promise<T>): Promise<T> {
        const run = this.#queue.then(work, work);
        this.#queue = run.then(
            () => undefined,
            () => undefined
        );
        return run;
    }

    async #open_and_hello(): Promise<HelloResponse> {
        // Another user of the same port (a provisioning, a discovery probe) may have taken the
        // link's handlers since the last open, so they are claimed again each time.
        this.#link.set_handlers({
            data: (chunk) => {
                this.#on_data(chunk);
            },
            lost: () => {
                this.#on_lost();
            }
        });
        await this.#open_with_retry();
        this.#client.connection_reset();
        try {
            // The product interface ignores this query; the SLCAN interface answers it, and its
            // opening `V` is harmless where a Hello's leading byte would open the CAN channel.
            this.#probe_bytes = [];
            await this.#write(SLCAN_VERSION_QUERY);
            await sleep(this.#options.slcan_probe_ms);
            const replied = this.#probe_bytes;
            this.#probe_bytes = null;
            if (replied.length > 0 && classify_slcan_reply(Uint8Array.from(replied)) === "slcan") {
                throw new NotProductPortError(
                    "this port answered the SLCAN version query: it is the Hub's SLCAN interface, not the Console product interface"
                );
            }
            // A delimiter, so the probe's bytes are a discarded fragment and not this Hello's start.
            await this.#write(Uint8Array.of(DELIMITER));
            const outbound = this.#client.begin_request(
                MESSAGE_TYPE.HELLO,
                encode_hello_request({
                    console_protocol_major: PROTOCOL_MAJOR,
                    console_protocol_minor: PROTOCOL_MINOR,
                    console_version: CONSOLE_VERSION
                })
            );
            if (!outbound.ok) {
                throw new Error(`Hello could not be sent: ${outbound.reason}`);
            }
            const arrival = await this.#send_and_wait(outbound.request_id, outbound.record, "Hello");
            const hello = read_hello_answer(arrival.payload);
            if (this.#shut_down) {
                throw new ConnectionClosedError("the project was closed while the port was being opened");
            }
            this.#hello = hello;
            return hello;
        } catch (error: unknown) {
            this.#probe_bytes = null;
            await this.#link.close().catch(() => undefined);
            throw error;
        }
    }

    async #open_with_retry(): Promise<void> {
        let last: unknown = null;
        for (let attempt = 0; attempt < this.#options.reconnect_attempts; attempt += 1) {
            if (this.#shut_down) {
                throw new ConnectionClosedError("the project was closed while the port was being opened");
            }
            try {
                await this.#link.open();
                return;
            } catch (error: unknown) {
                last = error;
                await sleep(this.#options.reconnect_delay_ms);
            }
        }
        throw new LinkLostError(`could not open the port: ${String(last)}`);
    }

    async #write(bytes: Uint8Array): Promise<void> {
        try {
            await this.#link.write(bytes);
        } catch (error: unknown) {
            this.#on_lost();
            throw new LinkLostError(`write failed: ${String(error)}`);
        }
    }

    /** The waiter goes in before the write: a fast device can answer before the write resolves. */
    async #send_and_wait(request_id: number, record: Uint8Array, what: string): Promise<ResponseArrival> {
        const answer = new Promise<ResponseArrival>((resolve, reject) => {
            const timer = setTimeout(() => {
                if (this.#waiters.get(request_id) === waiter) {
                    this.#waiters.delete(request_id);
                    reject(new AnswerTimeoutError(`${what} timed out after ${String(this.#options.request_timeout_ms)} ms`));
                }
            }, this.#options.request_timeout_ms);
            const waiter: Waiter = {
                resolve: (arrival) => {
                    clearTimeout(timer);
                    resolve(arrival);
                },
                reject: (error) => {
                    clearTimeout(timer);
                    reject(error);
                }
            };
            this.#waiters.set(request_id, waiter);
        });
        try {
            await this.#write(record);
        } catch (error: unknown) {
            void answer.catch(() => undefined);
            throw error;
        }
        return await answer;
    }

    #on_data(chunk: Uint8Array): void {
        if (this.#probe_bytes !== null) {
            this.#probe_bytes.push(...chunk);
            return;
        }
        for (const arrival of this.#client.consume(chunk)) {
            if (arrival.kind === "response") {
                const waiter = this.#waiters.get(arrival.request_id);
                if (waiter !== undefined) {
                    this.#waiters.delete(arrival.request_id);
                    waiter.resolve(arrival);
                }
            } else if (arrival.kind === "event" && arrival.telemetry !== null) {
                const event = arrival.telemetry;
                for (const lease of this.#leases) {
                    lease.telemetry_handler?.(event);
                }
            } else if (arrival.kind === "version_mismatch") {
                this.#fail_waiters(new VersionMismatchError(arrival.device_major, arrival.device_minor));
            }
        }
    }

    #on_lost(): void {
        const was_connected = this.#hello !== null;
        this.#hello = null;
        void this.#link.close().catch(() => undefined);
        this.#fail_waiters(new LinkLostError("the port went away"));
        if (was_connected) {
            for (const lease of Array.from(this.#leases)) {
                lease.lost_handler?.();
            }
        }
    }

    #fail_waiters(error: Error): void {
        const waiters = Array.from(this.#waiters.values());
        this.#waiters.clear();
        for (const waiter of waiters) {
            waiter.reject(error);
        }
    }
}
