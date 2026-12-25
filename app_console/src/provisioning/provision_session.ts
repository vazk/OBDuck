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
//   - A pending transaction that is not this tool's is left by a crash or a lost record, since
//     only one Console has the project open (D-088). It is aborted by its own ID and this
//     tool's transaction begun, without asking (docs/17 step 4).
//   - Nothing is begun that Hello already shows the device would refuse: another device,
//     another project, a lower revision, a larger bundle, or a provisioning state this Console
//     has no name for (D-090, D-091). The device's own checks stay authoritative.
//   - After a refused commit the code does not say whether staging survived. The session reads
//     GetProvisionStatus next and reports what it found (D-090), and the caller resumes or
//     begins again from that.
//
// Timing comes from the injected clock-free loop below: real timers in production, short ones
// in tests. The transport-level "never first send Hello into an unidentified port" rule is
// honoured by sending the harmless SLCAN version query first.

import { UsbClient } from "../protocol/usb_client";
import type { ResponseArrival } from "../protocol/usb_client";
import {
    decode_abort_provision_response,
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
    AbortProvisionResponse,
    BeginProvisionResponse,
    BundleManifest,
    CommitProvisionResponse,
    GetProvisionStatusResponse,
    GetStatusResponse,
    HelloResponse,
    ResponseStatus,
    SubscribeTelemetryResponse,
    TelemetryEvent,
    UnsubscribeTelemetryResponse,
    WriteProvisionChunkResponse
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
    /** Which request was refused, e.g. `CommitProvision`. */
    readonly what: string;
    readonly status: number;
    readonly detail_code: number;
    readonly human_detail: string;

    constructor(what: string, status: ResponseStatus) {
        const human = status.human_detail === "" ? "" : `: ${status.human_detail}`;
        super(`${what} refused by the device, status ${String(status.status)}, detail ${String(status.detail_code)}${human}`);
        this.what = what;
        this.status = status.status;
        this.detail_code = status.detail_code;
        this.human_detail = status.human_detail;
    }
}

/** The device refused a commit. `staging_kept` is what the GetProvisionStatus read right after
 * it found: true when this transaction is still staged, so a later run resumes it; false when
 * it is gone, so a later run begins again (D-085); null when that read did not answer. */
export class CommitRefusedError extends DeviceRefusedError {
    readonly staging_kept: boolean | null;

    constructor(status: ResponseStatus, staging_kept: boolean | null) {
        super("CommitProvision", status);
        this.staging_kept = staging_kept;
    }
}

/** The device speaks a product-protocol major this Console does not implement. Reported, not
 * retried: a reconnect cannot change the device's firmware. */
export class VersionMismatchError extends Error {
    readonly device_major: number;
    readonly device_minor: number;

    constructor(device_major: number, device_minor: number) {
        super(
            `the device speaks product protocol ${String(device_major)}.${String(device_minor)}; ` +
                `this Console speaks ${String(PROTOCOL_MAJOR)}.${String(PROTOCOL_MINOR)}`
        );
        this.device_major = device_major;
        this.device_minor = device_minor;
    }
}

/** The port answered as the SLCAN interface. The operator named the wrong one. */
export class NotProductPortError extends Error {}

export interface ProvisionPlan {
    bundle: Uint8Array;
    manifest: BundleManifest;
    transaction_id: Uint8Array;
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
    /** The request-id source. Null means the client's own, the platform CSPRNG (D-064); a test
     * injects one so that a played exchange's ids can be forced. */
    random_request_id: (() => number) | null;
    /** D-084: the project's Console ID, the `sender_id` of every `ExecuteCommand`. Null when
     * no project is open, as for `provision_cli status`. */
    sender_id: Uint8Array | null;
}

const DEFAULT_OPTIONS: SessionOptions = {
    report: () => undefined,
    request_timeout_ms: 8000,
    reconnect_attempts: 40,
    reconnect_delay_ms: 500,
    slcan_probe_ms: 300,
    random_request_id: null,
    sender_id: null
};

const hex = (bytes: Uint8Array): string => Buffer.from(bytes).toString("hex");

const same = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((byte, index) => byte === right[index]);

const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

/** The provisioning states this Console has a name for. Any other is unknown: never healthy,
 * and nothing is begun on it (D-091). */
const KNOWN_PROVISIONING_STATES: readonly number[] = [
    PROVISIONING_STATE.FACTORY,
    PROVISIONING_STATE.PROVISIONED,
    PROVISIONING_STATE.PENDING_TRANSACTION,
    PROVISIONING_STATE.FAULTED
];

/** The largest chunk to send: 1024 bytes, and no more than either limit the device advertised.
 * A zero is an advertisement left out, not a limit of nothing. */
const chunk_limit = (...advertised: number[]): number =>
    advertised.reduce((limit, value) => (value > 0 && value < limit ? value : limit), MAX_PROVISION_CHUNK_BYTES);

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
    #lost_handler: (() => void) | null = null;

    constructor(link: DeviceLink, options: Partial<SessionOptions> = {}) {
        this.#link = link;
        this.#options = { ...DEFAULT_OPTIONS, ...options };
        const random_request_id = this.#options.random_request_id;
        const sender_id = this.#options.sender_id;
        this.#client = new UsbClient(
            random_request_id === null
                ? { request_timeout_ms: this.#options.request_timeout_ms, sender_id }
                : { request_timeout_ms: this.#options.request_timeout_ms, random_request_id, sender_id }
        );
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
            } else if (arrival.kind === "version_mismatch" && this.#waiter !== null) {
                const waiter = this.#waiter;
                this.#waiter = null;
                waiter.reject(new VersionMismatchError(arrival.device_major, arrival.device_minor));
            }
        }
    }

    #on_lost(): void {
        const was_connected = this.#connected;
        this.#connected = false;
        if (was_connected && this.#lost_handler !== null) {
            this.#lost_handler();
        }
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
        return read_hello_answer(arrival.payload);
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
        // The revision the device ran before this transaction, from the first Hello of it.
        let first_revision = this.#connected ? this.#client.device?.project_revision ?? null : null;

        for (;;) {
            try {
                if (!this.#connected) {
                    const device = await this.connect();
                    first_revision ??= device.project_revision;
                    // docs/17 step 6: after any gap the device's own report decides, not an
                    // answer that may or may not have got here. It decides only when the
                    // revision advanced (D-086 (6)): a device already at the plan's revision
                    // says the same whether or not this commit activated, so the transaction
                    // runs again instead.
                    if (commit_sent && first_revision !== null && first_revision < plan.manifest.project_revision &&
                        this.#device_holds_plan(device, plan) && device.pending_transaction_id.length === 0) {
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

        // docs/17 step 1: Hello confirms target identity and capacity. Nothing is begun that
        // Hello already shows the device would refuse (D-090): another device, another project,
        // a lower revision, a larger bundle. A device with no stable ID yet is assigned the
        // manifest's, so there is nothing to match. A state with no name is never healthy
        // (D-091). The device's own checks remain authoritative.
        if (!KNOWN_PROVISIONING_STATES.includes(device.provisioning_state)) {
            throw new Error(
                `the device reports provisioning state ${String(device.provisioning_state)}, ` +
                    "which this Console has no name for; it begins nothing on it"
            );
        }
        if (device.device_id.length !== 0 && !same(device.device_id, plan.manifest.target_device_id)) {
            throw new Error(
                `the bundle targets device ${hex(plan.manifest.target_device_id)}, ` +
                    `but this device is ${hex(device.device_id)}`
            );
        }
        if (device.project_id.length !== 0 && !same(device.project_id, plan.manifest.project_id)) {
            throw new Error(
                `the device belongs to project ${hex(device.project_id)}, ` +
                    `not this bundle's ${hex(plan.manifest.project_id)}`
            );
        }
        if (device.project_id.length !== 0 && device.project_revision > plan.manifest.project_revision) {
            // The project file is older than the device: a stale copy, which nothing else in MVP
            // detects (D-088). The device would refuse the rollback anyway.
            throw new Error(
                `the device runs revision ${String(device.project_revision)} of this project and ` +
                    `the bundle is revision ${String(plan.manifest.project_revision)}: ` +
                    "this project file is older than the device"
            );
        }
        if (device.limits !== null && plan.bundle.length > device.limits.max_bundle_bytes) {
            throw new Error(
                `the bundle is ${String(plan.bundle.length)} bytes and the device advertises ` +
                    `max_bundle_bytes ${String(device.limits.max_bundle_bytes)}`
            );
        }

        const pending = device.provisioning_state === PROVISIONING_STATE.PENDING_TRANSACTION
            ? device.pending_transaction_id
            : new Uint8Array(0);

        if (pending.length !== 0 && same(pending, plan.transaction_id)) {
            // docs/17 step 4: after a disconnect or reboot the Console resumes only if the
            // device's status matches its transaction, so the status is read before anything
            // else is sent, and the chunks go on from the device's own next_offset.
            const offset = await this.#resume_offset(plan);
            this.#options.report(`resuming at offset ${String(offset)} of ${String(plan.bundle.length)}`);
            await this.#send_chunks(plan, offset, chunk_limit(device.limits?.max_provision_chunk ?? 0));
            return true;
        }

        if (pending.length !== 0) {
            // docs/17 step 4 and D-088: a transaction this Console's record does not name was
            // left by a crash or a lost record. It is aborted and this one begun, unasked.
            this.#options.report(`aborting the device's unknown pending transaction ${hex(pending)}`);
            await this.abort(pending);
        }

        const begin = await this.#exchange(
            MESSAGE_TYPE.BEGIN_PROVISION,
            encode_begin_provision_request({
                transaction_id: plan.transaction_id,
                manifest: plan.manifest,
                replace_pending: false
            }),
            "BeginProvision"
        );
        const began = read_begin_answer(begin.payload);

        let offset = began.next_offset;
        if (began.resumed) {
            offset = await this.#resume_offset(plan);
            this.#options.report(`resuming at offset ${String(offset)} of ${String(plan.bundle.length)}`);
        } else {
            this.#options.report(`begin ok, ${String(plan.bundle.length)} bytes to send`);
        }
        // BeginProvisionResponse.max_chunk_bytes equals SizeLimits.max_provision_chunk, and the
        // Console sends no chunk larger than either (D-090).
        await this.#send_chunks(plan, offset, chunk_limit(device.limits?.max_provision_chunk ?? 0, began.max_chunk_bytes));
        return began.resumed;
    }

    /** docs/17 step 4: the device's status must match this transaction, or nothing here is
     * safe to continue. Returns the offset the device needs next. */
    async #resume_offset(plan: ProvisionPlan): Promise<number> {
        const status = await this.#get_status(plan.transaction_id);
        if (!status.transaction_active ||
            !same(status.transaction_id, plan.transaction_id) ||
            !same(status.manifest_sha256, plan.manifest.sha256)) {
            throw new Error("the pending transaction does not match this bundle; aborting it and starting over would need an explicit replace");
        }
        return status.next_offset;
    }

    async #send_chunks(plan: ProvisionPlan, start: number, chunk_bytes: number): Promise<void> {
        let offset = start;
        while (offset < plan.bundle.length) {
            const end = Math.min(offset + chunk_bytes, plan.bundle.length);
            const arrival = await this.#exchange(
                MESSAGE_TYPE.WRITE_PROVISION_CHUNK,
                encode_write_provision_chunk_request({
                    transaction_id: plan.transaction_id,
                    offset,
                    data: plan.bundle.subarray(offset, end)
                }),
                `chunk at offset ${String(offset)}`
            );
            offset = read_chunk_answer(arrival.payload, offset).next_offset;
            this.#options.report(`sent ${String(offset)} of ${String(plan.bundle.length)}`);
        }
    }

    async #get_status(transaction_id: Uint8Array): Promise<GetProvisionStatusResponse> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.GET_PROVISION_STATUS,
            encode_get_provision_status_request({ transaction_id }),
            "GetProvisionStatus"
        );
        return read_provision_status_answer(arrival.payload);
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
        let committed: CommitProvisionResponse;
        try {
            committed = read_commit_answer(arrival.payload);
        } catch (error: unknown) {
            if (!(error instanceof DeviceRefusedError)) {
                throw error;
            }
            // D-090: whether staging survived is read, never inferred from the code. Several
            // refusals share a detail, and a retried commit may be answered from a cache.
            throw new CommitRefusedError(
                { status: error.status, detail_code: error.detail_code, human_detail: error.human_detail },
                await this.#still_staged(plan)
            );
        }
        this.#options.report(`commit accepted, revision ${String(committed.activated_project_revision)}`);
    }

    /** Whether the device still stages this transaction, or null when it does not say. */
    async #still_staged(plan: ProvisionPlan): Promise<boolean | null> {
        try {
            const status = await this.#get_status(plan.transaction_id);
            const kept = status.transaction_active && same(status.transaction_id, plan.transaction_id) &&
                same(status.manifest_sha256, plan.manifest.sha256);
            this.#options.report(kept ? "the refused transaction is still staged" : "the refused transaction is no longer staged");
            return kept;
        } catch (error: unknown) {
            this.#options.report(`GetProvisionStatus after the refused commit failed: ${String(error)}`);
            return null;
        }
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
        read_abort_answer(arrival.payload);
    }

    // --- status and live telemetry, for `provision_cli watch` (MVP step 4b) ---------------

    /** Every TelemetryEvent the device sends from now on. Events are not queued or replayed:
     * the next one is current state (docs/17). */
    on_telemetry(handler: ((event: TelemetryEvent) => void) | null): void {
        this.#telemetry_handler = handler;
    }

    /** Called when a connected link dies other than by close(): the live view's reconnect cue. */
    on_link_lost(handler: (() => void) | null): void {
        this.#lost_handler = handler;
    }

    /** The device the last Hello negotiated with, or null before one. */
    get device(): HelloResponse | null {
        return this.#client.device;
    }

    /** The session's Console ID, null when none was given. */
    get sender_id(): Uint8Array | null {
        return this.#options.sender_id;
    }

    async get_status(): Promise<GetStatusResponse> {
        const arrival = await this.#exchange(MESSAGE_TYPE.GET_STATUS, encode_get_status_request(), "GetStatus");
        return read_get_status_answer(arrival.payload);
    }

    /** Subscribes, naming the dictionary this Console decodes with; a device holding another
     * refuses rather than send values under it (invariant 1). */
    async subscribe_telemetry(requested_hz: number, expected_dictionary_sha256: Uint8Array): Promise<SubscribeTelemetryResponse> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.SUBSCRIBE_TELEMETRY,
            encode_subscribe_telemetry_request({ requested_hz, expected_dictionary_sha256 }),
            "SubscribeTelemetry"
        );
        return read_subscribe_answer(arrival.payload);
    }

    async unsubscribe_telemetry(): Promise<void> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.UNSUBSCRIBE_TELEMETRY,
            encode_unsubscribe_telemetry_request(),
            "UnsubscribeTelemetry"
        );
        read_unsubscribe_answer(arrival.payload);
    }

    async close(): Promise<void> {
        await this.#link.close().catch(() => undefined);
    }
}

const require_ok = (what: string, status: ResponseStatus): void => {
    if (status.status !== STATUS_CODE.OK) {
        throw new DeviceRefusedError(what, status);
    }
};

// How the session reads each answer. The decoded preamble decides (D-083): any status but OK
// is a refusal, whatever it is, and an answer that does not decode is a failure, never a
// success. Exported so the exchange corpus can put every played answer through the session's
// own judgement, including answers to requests only a test runner builds.

const accept = <T extends { status: ResponseStatus }>(what: string, decoded: T | null): T => {
    if (decoded === null) {
        throw new Error(`${what}: undecodable response`);
    }
    require_ok(what, decoded.status);
    return decoded;
};

export const read_hello_answer = (payload: Uint8Array): HelloResponse => {
    const hello = decode_hello_response(payload);
    if (hello === null) {
        throw new DeviceRefusedError("Hello", {
            status: STATUS_CODE.INTERNAL_ERROR,
            detail_code: 0,
            human_detail: "undecodable Hello response"
        });
    }
    return accept("Hello", hello);
};

export const read_get_status_answer = (payload: Uint8Array): GetStatusResponse =>
    accept("GetStatus", decode_get_status_response(payload));

export const read_begin_answer = (payload: Uint8Array): BeginProvisionResponse =>
    accept("BeginProvision", decode_begin_provision_response(payload));

/** A chunk's answer. An accepted chunk, `duplicate_accepted` included, gives the offset the
 * device needs next. */
export const read_chunk_answer = (payload: Uint8Array, offset: number): WriteProvisionChunkResponse =>
    accept(`chunk at offset ${String(offset)}`, decode_write_provision_chunk_response(payload));

export const read_provision_status_answer = (payload: Uint8Array): GetProvisionStatusResponse =>
    accept("GetProvisionStatus", decode_get_provision_status_response(payload));

export const read_commit_answer = (payload: Uint8Array): CommitProvisionResponse =>
    accept("CommitProvision", decode_commit_provision_response(payload));

export const read_abort_answer = (payload: Uint8Array): AbortProvisionResponse =>
    accept("AbortProvision", decode_abort_provision_response(payload));

export const read_subscribe_answer = (payload: Uint8Array): SubscribeTelemetryResponse =>
    accept("SubscribeTelemetry", decode_subscribe_telemetry_response(payload));

export const read_unsubscribe_answer = (payload: Uint8Array): UnsubscribeTelemetryResponse =>
    accept("UnsubscribeTelemetry", decode_unsubscribe_telemetry_response(payload));
