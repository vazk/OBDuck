// The Console side of the provisioning transaction, over any byte link.
//
// docs/17-mvp-usb-protocol.md § Transaction sequence is normative. This drives it end to end:
// Hello, Begin (or resume a pending transaction), chunks, Commit, then a reconnect and a
// Hello that proves which revision the device actually runs. It holds no codec of its own:
// `UsbClient`, `messages.ts` and the framing are the Console's protocol code.
//
// The serial port is behind `DeviceLink`, so the resume and retry logic can be tested without
// one, and the same code runs over a real port and over a pseudo-terminal. See
// `provision_cli.ts` for the real adapter.
//
// What a Console must not assume, per docs/17:
//
//   - A commit's reply is advisory. "Reconnecting Hello proves which revision became active",
//     so success is declared after that Hello and only after it.
//   - A disconnect at any point is normal. Within one run the session reconnects and resumes
//     from `GetProvisionStatus`; across runs, the caller persists the transaction identity
//     so it can do the same (see `PendingStore`).
//   - A pending transaction that is not this tool's is not this tool's to discard. It refuses
//     unless the operator explicitly asked to replace it (docs/17: an "explicitly confirmed"
//     replacing BeginProvision).
//
// Timing comes from the injected clock-free loop below: real timers in production, short ones
// in tests. The transport-level "never first send Hello into an unidentified port" rule is
// honoured by sending the harmless SLCAN version query first.

import { UsbClient } from "../protocol/usb_client";
import type { ResponseArrival } from "../protocol/usb_client";
import {
    decode_begin_provision_response,
    decode_commit_provision_response,
    decode_get_provision_status_response,
    decode_get_status_response,
    decode_hello_response,
    decode_subscribe_telemetry_response,
    decode_unsubscribe_telemetry_response,
    decode_write_provision_chunk_response,
    encode_abort_provision_request,
    encode_begin_provision_request,
    encode_commit_provision_request,
    encode_get_provision_status_request,
    encode_get_status_request,
    encode_hello_request,
    encode_subscribe_telemetry_request,
    encode_unsubscribe_telemetry_request,
    encode_write_provision_chunk_request
} from "../protocol/messages";
import type {
    BundleManifest,
    GetProvisionStatusResponse,
    GetStatusResponse,
    HelloResponse,
    ResponseStatus,
    SubscribeTelemetryResponse,
    TelemetryEvent
} from "../protocol/messages";
import {
    DELIMITER,
    MAX_PROVISION_CHUNK_BYTES,
    MESSAGE_TYPE,
    PROTOCOL_MAJOR,
    PROTOCOL_MINOR,
    PROVISIONING_STATE,
    STATUS_CODE
} from "../protocol/usb_constants";
import { classify_slcan_reply, SLCAN_VERSION_QUERY } from "../serial/slcan_identification";

export const CONSOLE_VERSION = "obduck-provision/1";

/** A byte stream to a device. Reopening re-enumerates: the same path, a new connection. */
export interface DeviceLink {
    open(): Promise<void>;
    write(bytes: Uint8Array): Promise<void>;
    close(): Promise<void>;
    /** Replaces the handlers. `lost` fires when the link dies other than by close(). */
    set_handlers(handlers: LinkHandlers): void;
}

export interface LinkHandlers {
    data(chunk: Uint8Array): void;
    lost(): void;
}

/** Thrown when the connection goes away; the caller reconnects and resumes. */
export class LinkLostError extends Error {}

/** The device answered, and the answer is no. Carries the machine-readable status. */
export class DeviceRefusedError extends Error {
    readonly status: number;
    readonly detail_code: number;
    readonly human_detail: string;

    constructor(what: string, status: ResponseStatus) {
        const human = status.human_detail === "" ? "" : `: ${status.human_detail}`;
        super(`${what} refused by the device, status ${String(status.status)}, detail ${String(status.detail_code)}${human}`);
        this.status = status.status;
        this.detail_code = status.detail_code;
        this.human_detail = status.human_detail;
    }
}

/** The port answered as the SLCAN interface. The operator named the wrong one. */
export class NotProductPortError extends Error {}

/** A different transaction is pending on the device and nobody confirmed replacing it. */
export class PendingTransactionError extends Error {
    readonly pending_transaction_id_hex: string;
    constructor(message: string, pending_transaction_id_hex: string) {
        super(message);
        this.pending_transaction_id_hex = pending_transaction_id_hex;
    }
}

export interface ProvisionPlan {
    bundle: Uint8Array;
    manifest: BundleManifest;
    transaction_id: Uint8Array;
    /** The operator confirmed replacing a pending transaction that is not this one. */
    replace_pending: boolean;
}

export interface ProvisionResult {
    device: HelloResponse;
    resumed: boolean;
    reconnects: number;
    revision: number;
}

export interface SessionOptions {
    report: (line: string) => void;
    request_timeout_ms: number;
    /** Attempts to reopen a port that has gone away, and the pause between them. */
    reconnect_attempts: number;
    reconnect_delay_ms: number;
    /** How long a probe waits for the SLCAN version reply before concluding silence. */
    slcan_probe_ms: number;
}

const DEFAULT_OPTIONS: SessionOptions = {
    report: () => undefined,
    request_timeout_ms: 8000,
    reconnect_attempts: 40,
    reconnect_delay_ms: 500,
    slcan_probe_ms: 300
};

const hex = (bytes: Uint8Array): string => Buffer.from(bytes).toString("hex");

const same = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((byte, index) => byte === right[index]);

const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

export class ProvisionSession {
    readonly #link: DeviceLink;
    readonly #options: SessionOptions;
    readonly #client: UsbClient;

    #waiter: {
        request_id: number;
        resolve: (arrival: ResponseArrival) => void;
        reject: (error: Error) => void;
    } | null = null;
    #probe_bytes: number[] | null = null;
    #connected = false;
    #telemetry_handler: ((event: TelemetryEvent) => void) | null = null;

    constructor(link: DeviceLink, options: Partial<SessionOptions> = {}) {
        this.#link = link;
        this.#options = { ...DEFAULT_OPTIONS, ...options };
        this.#client = new UsbClient({ request_timeout_ms: this.#options.request_timeout_ms });
        this.#link.set_handlers({
            data: (chunk) => this.#on_data(chunk),
            lost: () => this.#on_lost()
        });
    }

    #on_data(chunk: Uint8Array): void {
        if (this.#probe_bytes !== null) {
            this.#probe_bytes.push(...chunk);
            return;
        }
        for (const arrival of this.#client.consume(chunk)) {
            if (arrival.kind === "response" && this.#waiter !== null &&
                arrival.request_id === this.#waiter.request_id) {
                const waiter = this.#waiter;
                this.#waiter = null;
                waiter.resolve(arrival);
            } else if (arrival.kind === "event" && arrival.telemetry !== null &&
                this.#telemetry_handler !== null) {
                this.#telemetry_handler(arrival.telemetry);
            }
        }
    }

    #on_lost(): void {
        this.#connected = false;
        if (this.#waiter !== null) {
            const waiter = this.#waiter;
            this.#waiter = null;
            waiter.reject(new LinkLostError("the port went away"));
        }
    }

    /** Opens a port, proves it is not SLCAN, says Hello. Throws LinkLostError on failure. */
    async connect(): Promise<HelloResponse> {
        await this.#open_with_retry();
        this.#client.connection_reset();

        // The product interface ignores this query's bytes; the SLCAN interface answers it,
        // and its opening `V` is harmless where a Hello's leading `O` would open the CAN channel.
        this.#probe_bytes = [];
        await this.#write_or_lost(SLCAN_VERSION_QUERY);
        await sleep(this.#options.slcan_probe_ms);
        const replied = this.#probe_bytes;
        this.#probe_bytes = null;
        if (replied.length > 0 && classify_slcan_reply(Uint8Array.from(replied)) === "slcan") {
            throw new NotProductPortError(
                "this port answered the SLCAN version query: it is the Hub's SLCAN interface, " +
                    "not the Console product interface. Pass the other port."
            );
        }

        // A delimiter so the probe's bytes are a discarded fragment rather than the start of
        // this Hello record, then the negotiation.
        await this.#write_or_lost(Uint8Array.of(DELIMITER));
        const hello = await this.#say_hello();
        this.#connected = true;
        return hello;
    }

    // A write that finds the port gone is a lost link, which the caller retries, not a failure.
    // A Hub's TinyUSB ports vanish as it restarts after a commit, so a reconnect can open the
    // port in the moment before it goes and then lose this write.
    async #write_or_lost(bytes: Uint8Array): Promise<void> {
        try {
            await this.#link.write(bytes);
        } catch (error: unknown) {
            this.#on_lost();
            throw new LinkLostError(`write failed: ${String(error)}`);
        }
    }

    async #open_with_retry(): Promise<void> {
        let last: unknown = null;
        for (let attempt = 0; attempt < this.#options.reconnect_attempts; attempt += 1) {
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

    async #say_hello(): Promise<HelloResponse> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.HELLO,
            encode_hello_request({
                console_protocol_major: PROTOCOL_MAJOR,
                console_protocol_minor: PROTOCOL_MINOR,
                console_version: CONSOLE_VERSION
            }),
            "Hello"
        );
        const hello = decode_hello_response(arrival.payload);
        if (hello === null) {
            throw new DeviceRefusedError("Hello", {
                status: STATUS_CODE.INTERNAL_ERROR,
                detail_code: 0,
                human_detail: "undecodable Hello response"
            });
        }
        require_ok("Hello", hello.status);
        return hello;
    }

    async #exchange(message_type: number, payload: Uint8Array, what: string): Promise<ResponseArrival> {
        const outbound = this.#client.begin_request(message_type, payload);
        if (!outbound.ok) {
            throw new Error(`${what} could not be sent: ${outbound.reason}`);
        }
        // The waiter goes in before the write: a fast device can answer before the write's
        // own completion has been observed, and an unclaimed response would be lost.
        const response = this.#await_response(outbound.request_id, what);
        try {
            await this.#link.write(outbound.record);
        } catch (error: unknown) {
            this.#on_lost();
            void response.catch(() => undefined);
            throw new LinkLostError(`write failed: ${String(error)}`);
        }
        return await response;
    }

    #await_response(request_id: number, what: string): Promise<ResponseArrival> {
        return new Promise<ResponseArrival>((resolve, reject) => {
            const timer = setTimeout(() => {
                if (this.#waiter?.request_id === request_id) {
                    this.#waiter = null;
                    reject(new LinkLostError(`${what} timed out after ${String(this.#options.request_timeout_ms)} ms`));
                }
            }, this.#options.request_timeout_ms);
            this.#waiter = {
                request_id,
                resolve: (arrival) => {
                    clearTimeout(timer);
                    resolve(arrival);
                },
                reject: (error) => {
                    clearTimeout(timer);
                    reject(error);
                }
            };
        });
    }

    /** The full transaction, reconnecting across cable bumps and reboots along the way. */
    async provision(plan: ProvisionPlan): Promise<ProvisionResult> {
        let reconnects = 0;
        let resumed = false;
        let commit_sent = false;

        for (;;) {
            try {
                if (!this.#connected) {
                    const device = await this.connect();
                    // docs/17 step 6: after any gap the device's own report decides, not an
                    // answer that may or may not have got here.
                    if (commit_sent && this.#device_holds_plan(device, plan) && device.pending_transaction_id.length === 0) {
                        this.#options.report("commit confirmed by the reconnecting Hello");
                        return { device, resumed, reconnects, revision: device.project_revision };
                    }
                }
                resumed = (await this.#run_transaction(plan)) || resumed;
                commit_sent = true;
                await this.#commit(plan);
                return await this.#confirm(plan, resumed, reconnects);
            } catch (error: unknown) {
                if (!(error instanceof LinkLostError)) {
                    throw error;
                }
                reconnects += 1;
                if (reconnects > this.#options.reconnect_attempts) {
                    throw error;
                }
                this.#connected = false;
                this.#options.report(`link lost (${error.message}); reconnecting`);
                await this.#link.close().catch(() => undefined);
                await sleep(this.#options.reconnect_delay_ms);
            }
        }
    }

    #device_holds_plan(device: HelloResponse, plan: ProvisionPlan): boolean {
        return device.project_revision === plan.manifest.project_revision &&
            same(device.device_id, plan.manifest.target_device_id) &&
            same(device.project_id, plan.manifest.project_id);
    }

    /** Begin or resume, then every chunk. Returns whether it resumed an earlier transaction. */
    async #run_transaction(plan: ProvisionPlan): Promise<boolean> {
        const device = this.#client.device;
        if (device === null) {
            throw new LinkLostError("no negotiated device");
        }

        const pending = device.provisioning_state === PROVISIONING_STATE.PENDING_TRANSACTION
            ? device.pending_transaction_id
            : new Uint8Array(0);

        let replace = false;
        if (pending.length !== 0 && !same(pending, plan.transaction_id)) {
            if (!plan.replace_pending) {
                const pending_hex = hex(pending);
                throw new PendingTransactionError(
                    `the device holds a different pending transaction, ${pending_hex}. ` +
                        "Re-run with --replace-pending to discard it, or finish it first.",
                    pending_hex
                );
            }
            replace = true;
        }

        const begin = await this.#exchange(
            MESSAGE_TYPE.BEGIN_PROVISION,
            encode_begin_provision_request({
                transaction_id: plan.transaction_id,
                manifest: plan.manifest,
                replace_pending: replace
            }),
            "BeginProvision"
        );
        const began = decode_begin_provision_response(begin.payload);
        if (began === null) {
            throw new Error("BeginProvision: undecodable response");
        }
        require_ok("BeginProvision", began.status);

        let offset = began.next_offset;
        if (began.resumed) {
            // docs/17 step 4: the device's status must match this transaction, or nothing
            // here is safe to continue.
            const status = await this.#get_status(plan.transaction_id);
            if (!status.transaction_active ||
                !same(status.transaction_id, plan.transaction_id) ||
                !same(status.manifest_sha256, plan.manifest.sha256)) {
                throw new Error("the pending transaction does not match this bundle; aborting it and starting over would need an explicit replace");
            }
            offset = status.next_offset;
            this.#options.report(`resuming at offset ${String(offset)} of ${String(plan.bundle.length)}`);
        } else {
            this.#options.report(`begin ok, ${String(plan.bundle.length)} bytes to send`);
        }

        while (offset < plan.bundle.length) {
            const end = Math.min(offset + MAX_PROVISION_CHUNK_BYTES, plan.bundle.length);
            const arrival = await this.#exchange(
                MESSAGE_TYPE.WRITE_PROVISION_CHUNK,
                encode_write_provision_chunk_request({
                    transaction_id: plan.transaction_id,
                    offset,
                    data: plan.bundle.subarray(offset, end)
                }),
                `chunk at offset ${String(offset)}`
            );
            const written = decode_write_provision_chunk_response(arrival.payload);
            if (written === null) {
                throw new Error("WriteProvisionChunk: undecodable response");
            }
            require_ok(`chunk at offset ${String(offset)}`, written.status);
            offset = written.next_offset;
            this.#options.report(`sent ${String(offset)} of ${String(plan.bundle.length)}`);
        }
        return began.resumed;
    }

    async #get_status(transaction_id: Uint8Array): Promise<GetProvisionStatusResponse> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.GET_PROVISION_STATUS,
            encode_get_provision_status_request({ transaction_id }),
            "GetProvisionStatus"
        );
        const status = decode_get_provision_status_response(arrival.payload);
        if (status === null) {
            throw new Error("GetProvisionStatus: undecodable response");
        }
        require_ok("GetProvisionStatus", status.status);
        return status;
    }

    async #commit(plan: ProvisionPlan): Promise<void> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.COMMIT_PROVISION,
            encode_commit_provision_request({
                transaction_id: plan.transaction_id,
                sha256: plan.manifest.sha256,
                encoded_size: plan.manifest.encoded_size
            }),
            "CommitProvision"
        );
        const committed = decode_commit_provision_response(arrival.payload);
        if (committed === null) {
            throw new Error("CommitProvision: undecodable response");
        }
        require_ok("CommitProvision", committed.status);
        this.#options.report(`commit accepted, revision ${String(committed.activated_project_revision)}`);
    }

    /** docs/17 step 6: reconnect and let Hello say which revision actually became active. */
    async #confirm(plan: ProvisionPlan, resumed: boolean, reconnects: number): Promise<ProvisionResult> {
        this.#connected = false;
        await this.#link.close().catch(() => undefined);
        let attempts = 0;
        for (;;) {
            try {
                // The device restarts on activation, so the port may vanish and reappear; a
                // reconnect that lands before the restart dies with the link and is retried.
                await sleep(this.#options.reconnect_delay_ms);
                const device = await this.connect();
                if (!this.#device_holds_plan(device, plan)) {
                    throw new Error(
                        `after the commit the device reports revision ${String(device.project_revision)} ` +
                            `and project ${hex(device.project_id)}, not revision ` +
                            `${String(plan.manifest.project_revision)}`
                    );
                }
                this.#options.report(`confirmed: the device reports revision ${String(device.project_revision)}`);
                return { device, resumed, reconnects, revision: device.project_revision };
            } catch (error: unknown) {
                if (!(error instanceof LinkLostError)) {
                    throw error;
                }
                attempts += 1;
                if (attempts > this.#options.reconnect_attempts) {
                    throw new Error(`the device did not come back after the commit: ${error.message}`);
                }
                this.#connected = false;
                await this.#link.close().catch(() => undefined);
            }
        }
    }

    /** Discards a pending transaction, by id. Part of the operator's recovery path. */
    async abort(transaction_id: Uint8Array): Promise<void> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.ABORT_PROVISION,
            encode_abort_provision_request({ transaction_id }),
            "AbortProvision"
        );
        const status = decode_response_status(arrival);
        require_ok("AbortProvision", status);
    }

    // --- status and live telemetry, for `provision_cli watch` (MVP step 4b) ---------------

    /** Every TelemetryEvent the device sends from now on. Events are not queued or replayed:
     * the next one is current state (docs/17). */
    on_telemetry(handler: ((event: TelemetryEvent) => void) | null): void {
        this.#telemetry_handler = handler;
    }

    async get_status(): Promise<GetStatusResponse> {
        const arrival = await this.#exchange(MESSAGE_TYPE.GET_STATUS, encode_get_status_request(), "GetStatus");
        const status = decode_get_status_response(arrival.payload);
        if (status === null) {
            throw new Error("GetStatus: undecodable response");
        }
        require_ok("GetStatus", status.status);
        return status;
    }

    /** Subscribes, naming the dictionary this Console decodes with; a device holding another
     * refuses rather than send values under it (invariant 1). */
    async subscribe_telemetry(requested_hz: number, expected_dictionary_sha256: Uint8Array): Promise<SubscribeTelemetryResponse> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.SUBSCRIBE_TELEMETRY,
            encode_subscribe_telemetry_request({ requested_hz, expected_dictionary_sha256 }),
            "SubscribeTelemetry"
        );
        const response = decode_subscribe_telemetry_response(arrival.payload);
        if (response === null) {
            throw new Error("SubscribeTelemetry: undecodable response");
        }
        require_ok("SubscribeTelemetry", response.status);
        return response;
    }

    async unsubscribe_telemetry(): Promise<void> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.UNSUBSCRIBE_TELEMETRY,
            encode_unsubscribe_telemetry_request(),
            "UnsubscribeTelemetry"
        );
        const response = decode_unsubscribe_telemetry_response(arrival.payload);
        if (response === null) {
            throw new Error("UnsubscribeTelemetry: undecodable response");
        }
        require_ok("UnsubscribeTelemetry", response.status);
    }

    async close(): Promise<void> {
        await this.#link.close().catch(() => undefined);
    }
}

const decode_response_status = (arrival: ResponseArrival): ResponseStatus => {
    if (arrival.status === null) {
        throw new Error("a response carried no status");
    }
    return arrival.status;
};

const require_ok = (what: string, status: ResponseStatus): void => {
    if (status.status !== STATUS_CODE.OK) {
        throw new DeviceRefusedError(what, status);
    }
};
