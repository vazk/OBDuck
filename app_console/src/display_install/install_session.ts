// The Console side of a layout install on a directly attached Gauge, over any byte link (D-094).
//
// docs/17-mvp-usb-protocol.md § "Object transfer and layout install" is normative, and this is
// its sequence, shaped like `../provisioning/provision_session.ts`:
//
//   1. Hello identifies the device by its stable ID, never by its port path. Nothing is sent to a
//      device that is not a Gauge, is FACTORY or FAULTED, or is not the bundle's target.
//   2. GetStatus: the Gauge must hold the dictionary the bundle was compiled against, or the
//      operator provisions it first.
//   3. GetObjectStatus: the formats, the size limit, the panel the Gauge identified as, the
//      active object and any pending transaction. A bundle already active is not sent again; a
//      pending transaction that is not this plan's is aborted unasked (D-088).
//   4. BeginObjectTransfer, which resumes when the transaction and manifest are this plan's. The
//      answer's max_chunk_bytes binds the chunks.
//   5. WriteObjectChunk from the device's own next_offset. After a disconnect or a reboot the
//      session reconnects, reads GetObjectTransferStatus, and resumes only when the transaction
//      ID and the manifest's SHA-256 are its own.
//   6. CommitObjectTransfer. The Gauge restarts once its answer is queued. After a refused
//      commit the code does not say whether staging survived, so the session reads
//      GetObjectTransferStatus next and reports what it found, as provisioning does (D-090): the
//      caller resumes the transaction when it is still staged and begins again when it is not.
//   7. A reconnecting Hello and GetObjectStatus prove which object is active. The session trusts
//      them over the commit's answer: success is declared after them and only after them.
//
// The low-level calls are public too, each sending exactly one request, so a played corpus can
// drive the session step by step through the same readers its install uses. The session holds
// no codec of its own: `../protocol/object_messages.ts`, `UsbClient` and the framing are the
// Console's protocol code.
//
// However many retries each loop allows, the session gives up once the Gauge has answered nothing
// for `give_up_after_ms` (a minute by default, counted on the monotonic clock, so a wall-clock
// step does not end or prolong it), so a Gauge that never comes back holds the port for about
// that long, not for the product of the nested retry counts. That holds inside a single port call
// too: an open or a write is given only what is left of the limit, so a hung Gauge whose port
// never opens or never drains ends the session as a lost link. Once the commit has been sent,
// giving up is `committed_unconfirmed`, never a failure: whether its answer came back or was lost,
// the Gauge may have activated the bundle, and only its own status can say.
//
// The same holds for every other failure after the commit until this plan's Gauge, known by its
// Hello, has answered GetObjectStatus: another device on the port, a version it does not share, a
// refusal or an unreadable answer is `committed_unconfirmed`, with the reason, never a refusal.
// Only that Gauge's status showing another object active is `NOT_CONFIRMED`.
//
// Cancel is the `signal` option. Once it aborts, the session stops at its next await, whatever it
// was waiting for, and throws `InstallCancelledError`: it never sends another request, opens the
// port again or retries, so it can never abort or replace a transfer after the cancel. What the
// Gauge staged stays staged for a later install to resume. A link that refuses with
// `InstallCancelledError` stops the session the same way.

import {
    DeviceRefusedError,
    LinkLostError,
    NotProductPortError,
    VersionMismatchError
} from "../provisioning/provision_session";
import type { DeviceLink } from "../provisioning/provision_session";
import {
    decode_get_status_response,
    decode_hello_response,
    encode_get_status_request,
    encode_hello_request
} from "../protocol/messages";
import type { GetStatusResponse, HelloResponse, ResponseStatus } from "../protocol/messages";
import {
    decode_abort_object_transfer_response,
    decode_begin_object_transfer_response,
    decode_commit_object_transfer_response,
    decode_get_object_status_response,
    decode_get_object_transfer_status_response,
    decode_identify_gauge_response,
    decode_write_object_chunk_response,
    encode_abort_object_transfer_request,
    encode_begin_object_transfer_request,
    encode_commit_object_transfer_request,
    encode_get_object_status_request,
    encode_get_object_transfer_status_request,
    encode_identify_gauge_request,
    encode_write_object_chunk_request
} from "../protocol/object_messages";
import type {
    AbortObjectTransferResponse,
    BeginObjectTransferResponse,
    CommitObjectTransferResponse,
    GetObjectStatusResponse,
    GetObjectTransferStatusResponse,
    IdentifyGaugeResponse,
    ObjectManifest,
    WriteObjectChunkResponse
} from "../protocol/object_messages";
import { UsbClient } from "../protocol/usb_client";
import type { ResponseArrival } from "../protocol/usb_client";
import {
    DELIMITER,
    DETAIL_CODE,
    DEVICE_ROLE,
    MAX_OBJECT_CHUNK_BYTES,
    MESSAGE_TYPE,
    OBJECT_TYPE,
    PROTOCOL_MAJOR,
    PROTOCOL_MINOR,
    PROVISIONING_STATE,
    STATUS_CODE
} from "../protocol/usb_constants";
import { classify_slcan_reply, SLCAN_VERSION_QUERY } from "../serial/slcan_identification";
import { gauge_image_of, gauge_refusal_for_plan, type InstallPlan } from "./install_plan";

export const INSTALL_CONSOLE_VERSION = "obduck-display-install/1";

/** Why the Console refused to go on, before or after asking the device. Machine-readable. */
export type InstallRefusal =
    | "NOT_A_GAUGE"
    | "NOT_PROVISIONED"
    | "UNKNOWN_PROVISIONING_STATE"
    | "WRONG_DEVICE"
    | "WRONG_HARDWARE"
    | "DICTIONARY_MISMATCH"
    | "OBJECT_TRANSFER_UNSUPPORTED"
    | "FORMAT_UNSUPPORTED"
    | "IMAGE_UNSUPPORTED"
    | "BUNDLE_TOO_LARGE"
    | "DISPLAY_UNAVAILABLE"
    | "PANEL_MISMATCH"
    | "TRANSACTION_MISMATCH"
    | "STORE_FAILED"
    | "NOT_CONFIRMED";

/** The install was cancelled: the session stopped, and sent nothing after the cancel. */
export class InstallCancelledError extends Error {}

export class InstallRefusedError extends Error {
    readonly refusal: InstallRefusal;

    constructor(refusal: InstallRefusal, message: string) {
        super(`${refusal}: ${message}`);
        this.refusal = refusal;
    }
}

/** The Gauge refused the commit. `staging_kept` is what GetObjectTransferStatus, read right after
 * the refusal, found: true when this plan's transaction is still staged, so a later install under
 * the same transaction ID resumes it; false when it is gone (D-085), so a later install begins
 * again; null when that read did not answer. */
export class ObjectCommitRefusedError extends DeviceRefusedError {
    readonly staging_kept: boolean | null;

    constructor(status: ResponseStatus, staging_kept: boolean | null) {
        super("CommitObjectTransfer", status);
        this.staging_kept = staging_kept;
    }
}

export type InstallOutcome =
    | {
          kind: "installed";
          /** What the reconnecting GetObjectStatus reported, or the one after an already-active
           * commit that needed no restart. */
          status: GetObjectStatusResponse;
          resumed: boolean;
          reconnects: number;
      }
    | { kind: "already_installed"; status: GetObjectStatusResponse }
    | {
          /** The commit was sent, and the device did not come back to say what is active: the
           * Gauge may have activated the bundle. The caller asks again later; nothing here is
           * evidence of success, or of failure. */
          kind: "committed_unconfirmed";
          /** The commit's answer, or null when it was lost. */
          commit: CommitObjectTransferResponse | null;
          reason: string;
      };

export interface InstallSessionOptions {
    report: (line: string) => void;
    request_timeout_ms: number;
    reconnect_attempts: number;
    reconnect_delay_ms: number;
    slcan_probe_ms: number;
    /** Null: the client's own CSPRNG (D-064). A test injects one to force a played corpus's ids. */
    random_request_id: (() => number) | null;
    /** Cancels the session for good. Null: it runs until it ends by itself. */
    signal: AbortSignal | null;
    /** The longest the session goes on with no answer from the Gauge before it gives up, ms,
     * across every retry loop it is in. */
    give_up_after_ms: number;
}

const DEFAULT_OPTIONS: InstallSessionOptions = {
    report: () => undefined,
    request_timeout_ms: 8000,
    reconnect_attempts: 40,
    reconnect_delay_ms: 500,
    slcan_probe_ms: 300,
    random_request_id: null,
    signal: null,
    give_up_after_ms: 60_000
};

const hex = (bytes: Uint8Array): string => Buffer.from(bytes).toString("hex");

const same = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((byte, index) => byte === right[index]);

const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

const cancelled_error = (): InstallCancelledError => new InstallCancelledError("the install was cancelled");

const KNOWN_PROVISIONING_STATES: readonly number[] = [
    PROVISIONING_STATE.FACTORY,
    PROVISIONING_STATE.PROVISIONED,
    PROVISIONING_STATE.PENDING_TRANSACTION,
    PROVISIONING_STATE.FAULTED
];

export class DisplayInstallSession {
    readonly #link: DeviceLink;
    readonly #options: InstallSessionOptions;
    readonly #client: UsbClient;

    #waiter: {
        request_id: number;
        resolve: (arrival: ResponseArrival) => void;
        reject: (error: Error) => void;
    } | null = null;
    #probe_bytes: number[] | null = null;
    #connected = false;
    /** When the Gauge last answered, or the session began, on the monotonic clock: what
     * `give_up_after_ms` counts from. */
    #last_heard_ms = performance.now();

    constructor(link: DeviceLink, options: Partial<InstallSessionOptions> = {}) {
        this.#link = link;
        this.#options = { ...DEFAULT_OPTIONS, ...options };
        const random_request_id = this.#options.random_request_id;
        this.#client = new UsbClient(
            random_request_id === null
                ? { request_timeout_ms: this.#options.request_timeout_ms }
                : { request_timeout_ms: this.#options.request_timeout_ms, random_request_id }
        );
        this.#link.set_handlers({
            data: (chunk) => this.#on_data(chunk),
            lost: () => this.#on_lost()
        });
    }

    // --- the connection, as provision_session.ts keeps it ------------------------

    #on_data(chunk: Uint8Array): void {
        if (this.#probe_bytes !== null) {
            this.#probe_bytes.push(...chunk);
            return;
        }
        for (const arrival of this.#client.consume(chunk)) {
            this.#last_heard_ms = performance.now();
            if (arrival.kind === "response" && this.#waiter !== null && arrival.request_id === this.#waiter.request_id) {
                const waiter = this.#waiter;
                this.#waiter = null;
                waiter.resolve(arrival);
            } else if (arrival.kind === "version_mismatch" && this.#waiter !== null) {
                const waiter = this.#waiter;
                this.#waiter = null;
                waiter.reject(new VersionMismatchError(arrival.device_major, arrival.device_minor));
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

    /** The device the last Hello negotiated with, or null. */
    get device(): HelloResponse | null {
        return this.#client.device;
    }

    get connected(): boolean {
        return this.#connected;
    }

    /** Opens the port, proves it is not SLCAN, says Hello. Throws LinkLostError on failure. */
    async connect(): Promise<HelloResponse> {
        await this.#open_with_retry();
        this.#client.connection_reset();
        const replied: number[] = [];
        this.#probe_bytes = replied;
        try {
            await this.#write_or_lost(SLCAN_VERSION_QUERY);
            await this.#sleep(this.#options.slcan_probe_ms);
        } finally {
            this.#probe_bytes = null;
        }
        if (replied.length > 0 && classify_slcan_reply(Uint8Array.from(replied)) === "slcan") {
            throw new NotProductPortError("this port answered the SLCAN version query: it is a Hub's SLCAN interface, not a Gauge");
        }
        await this.#write_or_lost(Uint8Array.of(DELIMITER));
        const arrival = await this.#exchange(
            MESSAGE_TYPE.HELLO,
            encode_hello_request({
                console_protocol_major: PROTOCOL_MAJOR,
                console_protocol_minor: PROTOCOL_MINOR,
                console_version: INSTALL_CONSOLE_VERSION
            }),
            "Hello"
        );
        const hello = accept("Hello", decode_hello_response(arrival.payload));
        this.#connected = true;
        return hello;
    }

    async close(): Promise<void> {
        this.#connected = false;
        await this.#link.close().catch(() => undefined);
    }

    async #open_with_retry(): Promise<void> {
        let last: unknown = null;
        for (let attempt = 0; attempt < Math.max(1, this.#options.reconnect_attempts); attempt += 1) {
            try {
                await this.#step(() => this.#link.open(), true);
                return;
            } catch (error: unknown) {
                if (error instanceof InstallCancelledError) {
                    throw error;
                }
                // An open the silence limit stopped waiting for may still complete: closing the
                // link now makes it close that port rather than keep it (`SerialLink`).
                await this.#link.close().catch(() => undefined);
                last = error;
                this.#give_up_if_silent();
                await this.#sleep(this.#options.reconnect_delay_ms);
            }
        }
        throw new LinkLostError(`could not open the port: ${String(last)}`);
    }

    async #write_or_lost(bytes: Uint8Array): Promise<void> {
        try {
            await this.#step(() => this.#link.write(bytes), true);
        } catch (error: unknown) {
            if (error instanceof InstallCancelledError) {
                throw error;
            }
            this.#on_lost();
            throw new LinkLostError(`write failed: ${String(error)}`);
        }
    }

    async #exchange(message_type: number, payload: Uint8Array, what: string): Promise<ResponseArrival> {
        // Nothing is awaited between this check and the write: no request leaves after a cancel.
        this.#stop_if_cancelled();
        const outbound = this.#client.begin_request(message_type, payload);
        if (!outbound.ok) {
            throw new Error(`${what} could not be sent: ${outbound.reason}`);
        }
        const response = this.#await_response(outbound.request_id, what);
        try {
            await this.#step(() => this.#link.write(outbound.record), true);
        } catch (error: unknown) {
            void response.catch(() => undefined);
            if (error instanceof InstallCancelledError) {
                throw error;
            }
            this.#on_lost();
            throw new LinkLostError(`write failed: ${String(error)}`);
        }
        const arrival = await response;
        this.#stop_if_cancelled();
        return arrival;
    }

    /** The answer to `request_id`. A cancel rejects it at once, never waiting out the timeout. */
    #await_response(request_id: number, what: string): Promise<ResponseArrival> {
        return new Promise<ResponseArrival>((resolve, reject) => {
            const signal = this.#options.signal;
            const forget = (): void => {
                if (this.#waiter?.request_id === request_id) {
                    this.#waiter = null;
                    this.#client.abandon_request(request_id);
                }
            };
            const settle = (): void => {
                clearTimeout(timer);
                signal?.removeEventListener("abort", on_abort);
            };
            const on_abort = (): void => {
                forget();
                settle();
                reject(cancelled_error());
            };
            const timer = setTimeout(() => {
                if (this.#waiter?.request_id === request_id) {
                    forget();
                    settle();
                    reject(new LinkLostError(`${what} timed out after ${String(this.#options.request_timeout_ms)} ms`));
                }
            }, this.#options.request_timeout_ms);
            this.#waiter = {
                request_id,
                resolve: (arrival) => {
                    settle();
                    resolve(arrival);
                },
                reject: (error) => {
                    settle();
                    reject(error);
                }
            };
            if (signal?.aborted === true) {
                on_abort();
            } else {
                signal?.addEventListener("abort", on_abort, { once: true });
            }
        });
    }

    // --- the silence limit ----------------------------------------------------------------

    #silent_too_long(): boolean {
        return performance.now() - this.#last_heard_ms > this.#options.give_up_after_ms;
    }

    #silence_error(): LinkLostError {
        return new LinkLostError(
            `the Gauge has not answered for ${String(Math.round((performance.now() - this.#last_heard_ms) / 1000))} s; giving up`
        );
    }

    #give_up_if_silent(): void {
        if (this.#silent_too_long()) {
            throw this.#silence_error();
        }
    }

    // --- cancel ------------------------------------------------------------------------

    #stop_if_cancelled(): void {
        if (this.#options.signal?.aborted === true) {
            throw cancelled_error();
        }
    }

    /** Starts `work` only when not cancelled, and stops waiting for it the moment a cancel comes,
     * so a cancelled session goes no further than the await it was at.
     *
     * A link operation (`bounded`) is also given only what is left of the silence limit: an open
     * that never completes, or a write whose drain blocks because a hung Gauge stopped reading,
     * rejects with the silence error, a `LinkLostError`, once the Gauge has answered nothing for
     * `give_up_after_ms`, and the session ends as for any lost link. A sleep is not bounded: it
     * is short, and the step after it finds the limit passed. */
    async #step<T>(work: () => Promise<T>, bounded: boolean): Promise<T> {
        this.#stop_if_cancelled();
        if (bounded) {
            this.#give_up_if_silent();
        }
        const signal = this.#options.signal;
        if (signal === null && !bounded) {
            return await work();
        }
        let on_abort = (): void => undefined;
        let timer: ReturnType<typeof setTimeout> | undefined;
        const stopped = new Promise<never>((_resolve, reject) => {
            on_abort = () => {
                reject(cancelled_error());
            };
            signal?.addEventListener("abort", on_abort, { once: true });
            if (bounded) {
                // An answer that arrives meanwhile moves the limit, so it is looked at again then.
                const arm = (): void => {
                    const left = this.#options.give_up_after_ms - (performance.now() - this.#last_heard_ms);
                    timer = setTimeout(() => {
                        if (this.#silent_too_long()) {
                            reject(this.#silence_error());
                        } else {
                            arm();
                        }
                    }, Math.max(0, left) + 1);
                };
                arm();
            }
        });
        try {
            const result = await Promise.race([work(), stopped]);
            this.#stop_if_cancelled();
            return result;
        } finally {
            clearTimeout(timer);
            signal?.removeEventListener("abort", on_abort);
        }
    }

    async #sleep(ms: number): Promise<void> {
        await this.#step(() => sleep(ms), false);
    }

    // --- one request each ----------------------------------------------------------

    async get_status(): Promise<GetStatusResponse> {
        const arrival = await this.#exchange(MESSAGE_TYPE.GET_STATUS, encode_get_status_request(), "GetStatus");
        return accept("GetStatus", decode_get_status_response(arrival.payload));
    }

    async get_object_status(object_type: number = OBJECT_TYPE.DISPLAY_BUNDLE): Promise<GetObjectStatusResponse> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.GET_OBJECT_STATUS,
            encode_get_object_status_request({ object_type }),
            "GetObjectStatus"
        );
        return accept("GetObjectStatus", decode_get_object_status_response(arrival.payload));
    }

    async begin_transfer(transaction_id: Uint8Array, manifest: ObjectManifest | null): Promise<BeginObjectTransferResponse> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER,
            encode_begin_object_transfer_request({ transaction_id, manifest }),
            "BeginObjectTransfer"
        );
        return accept("BeginObjectTransfer", decode_begin_object_transfer_response(arrival.payload));
    }

    async write_chunk(transaction_id: Uint8Array, offset: number, data: Uint8Array): Promise<WriteObjectChunkResponse> {
        const what = `chunk at offset ${String(offset)}`;
        const arrival = await this.#exchange(
            MESSAGE_TYPE.WRITE_OBJECT_CHUNK,
            encode_write_object_chunk_request({ transaction_id, offset, data }),
            what
        );
        return accept(what, decode_write_object_chunk_response(arrival.payload));
    }

    async get_transfer_status(): Promise<GetObjectTransferStatusResponse> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.GET_OBJECT_TRANSFER_STATUS,
            encode_get_object_transfer_status_request(),
            "GetObjectTransferStatus"
        );
        return accept("GetObjectTransferStatus", decode_get_object_transfer_status_response(arrival.payload));
    }

    async commit_transfer(transaction_id: Uint8Array, sha256: Uint8Array, encoded_size: number): Promise<CommitObjectTransferResponse> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER,
            encode_commit_object_transfer_request({ transaction_id, sha256, encoded_size }),
            "CommitObjectTransfer"
        );
        return accept("CommitObjectTransfer", decode_commit_object_transfer_response(arrival.payload));
    }

    async abort_transfer(transaction_id: Uint8Array): Promise<AbortObjectTransferResponse> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.ABORT_OBJECT_TRANSFER,
            encode_abort_object_transfer_request({ transaction_id }),
            "AbortObjectTransfer"
        );
        return accept("AbortObjectTransfer", decode_abort_object_transfer_response(arrival.payload));
    }

    /** Shows the identification pattern for `duration_ms`, which the Gauge clamps to 30 s; 0 ends
     * it. The answer says what the Gauge will show. */
    async identify(duration_ms: number): Promise<IdentifyGaugeResponse> {
        const arrival = await this.#exchange(
            MESSAGE_TYPE.IDENTIFY_GAUGE,
            encode_identify_gauge_request({ duration_ms }),
            "IdentifyGauge"
        );
        return accept("IdentifyGauge", decode_identify_gauge_response(arrival.payload));
    }

    // --- the install ------------------------------------------------------------------

    /** docs/17 step 1: whether Hello shows a device this plan may go to. */
    #check_identity(device: HelloResponse, plan: InstallPlan): void {
        if (device.device_kind !== DEVICE_ROLE.GAUGE) {
            throw new InstallRefusedError("NOT_A_GAUGE", `the device is kind ${String(device.device_kind)}; only a Gauge takes a layout`);
        }
        if (!KNOWN_PROVISIONING_STATES.includes(device.provisioning_state)) {
            throw new InstallRefusedError(
                "UNKNOWN_PROVISIONING_STATE",
                `provisioning state ${String(device.provisioning_state)} has no name here (D-091)`
            );
        }
        if (device.provisioning_state === PROVISIONING_STATE.FACTORY || device.provisioning_state === PROVISIONING_STATE.FAULTED) {
            throw new InstallRefusedError("NOT_PROVISIONED", "provision the Gauge first: it takes a layout only with a valid configuration");
        }
        if (!same(device.device_id, plan.manifest.target_device_id)) {
            throw new InstallRefusedError(
                "WRONG_DEVICE",
                `the bundle is for ${hex(plan.manifest.target_device_id)}, and this Gauge is ${hex(device.device_id)}`
            );
        }
        if (device.hardware_revision !== plan.manifest.target_hw) {
            throw new InstallRefusedError(
                "WRONG_HARDWARE",
                `the bundle is for '${plan.manifest.target_hw}', and this Gauge is '${device.hardware_revision}'`
            );
        }
    }

    /** docs/17 steps 2 and 3. Returns the object status, which names any pending transaction. */
    async #preflight(plan: InstallPlan): Promise<GetObjectStatusResponse> {
        const status = await this.get_status();
        if (status.report === null || !same(status.report.dictionary_sha256, plan.dictionary_sha256)) {
            throw new InstallRefusedError(
                "DICTIONARY_MISMATCH",
                "the Gauge holds another dictionary than the bundle was compiled against: provision it, or recompile"
            );
        }
        let objects: GetObjectStatusResponse;
        try {
            objects = await this.get_object_status(OBJECT_TYPE.DISPLAY_BUNDLE);
        } catch (error: unknown) {
            if (error instanceof DeviceRefusedError && error.status === STATUS_CODE.UNSUPPORTED) {
                throw new InstallRefusedError("OBJECT_TRANSFER_UNSUPPORTED", "this Gauge's firmware takes no layout: update it");
            }
            throw error;
        }
        // The formats it decodes, and, once GetObjectStatus says, the styles, fonts and units its
        // image has (D-100).
        const refused = gauge_refusal_for_plan(objects, plan, gauge_image_of(objects));
        if (refused !== null) {
            throw new InstallRefusedError(refused.refusal, refused.message);
        }
        if (plan.bundle.length > objects.max_encoded_bytes) {
            throw new InstallRefusedError(
                "BUNDLE_TOO_LARGE",
                `the bundle is ${String(plan.bundle.length)} bytes and the Gauge takes ${String(objects.max_encoded_bytes)}`
            );
        }
        const panel = objects.display?.display_profile ?? 0;
        if (panel === 0) {
            throw new InstallRefusedError("DISPLAY_UNAVAILABLE", "the Gauge's panel did not start");
        }
        if (panel !== plan.display_profile) {
            throw new InstallRefusedError(
                "PANEL_MISMATCH",
                `the bundle was compiled for panel ${String(plan.display_profile)}, and this Gauge's is ${String(panel)}`
            );
        }
        return objects;
    }

    /** Begin, or resume a transaction the device holds for this plan, then send every chunk. */
    async #transfer(plan: InstallPlan, pending: Uint8Array): Promise<boolean> {
        let resuming = false;
        if (pending.length !== 0) {
            const staged = await this.get_transfer_status();
            if (staged.transaction_active && same(staged.transaction_id, plan.transaction_id) &&
                same(staged.manifest_sha256, plan.manifest.sha256)) {
                resuming = true;
            } else if (staged.transaction_active) {
                // D-088: one Console has the project open, so a transaction this plan does not
                // name was left by a crash. It is aborted by its own ID, unasked.
                this.#options.report(`aborting the Gauge's unknown pending transaction ${hex(staged.transaction_id)}`);
                await this.abort_transfer(staged.transaction_id);
            }
        }
        const began = await this.begin_transfer(plan.transaction_id, plan.manifest);
        if (!same(began.transaction_id, plan.transaction_id)) {
            throw new InstallRefusedError("TRANSACTION_MISMATCH", "BeginObjectTransfer answered for another transaction");
        }
        if (began.max_chunk_bytes === 0) {
            throw new InstallRefusedError("TRANSACTION_MISMATCH", "BeginObjectTransfer advertised no chunk size");
        }
        if (resuming && !began.resumed) {
            this.#options.report("the Gauge began the transaction afresh");
        }
        const chunk_bytes = Math.min(MAX_OBJECT_CHUNK_BYTES, began.max_chunk_bytes);
        let offset = began.next_offset;
        this.#options.report(`${began.resumed ? "resuming" : "beginning"} at ${String(offset)} of ${String(plan.bundle.length)}`);
        while (offset < plan.bundle.length) {
            const end = Math.min(offset + chunk_bytes, plan.bundle.length);
            const written = await this.write_chunk(plan.transaction_id, offset, plan.bundle.subarray(offset, end));
            if (written.next_offset <= offset || written.next_offset > plan.bundle.length) {
                throw new InstallRefusedError(
                    "TRANSACTION_MISMATCH",
                    `the Gauge answered next offset ${String(written.next_offset)} to a chunk at ${String(offset)}`
                );
            }
            offset = written.next_offset;
        }
        return began.resumed;
    }

    /** Whether the device's active object is this plan's bundle. */
    #holds(status: GetObjectStatusResponse, plan: InstallPlan): boolean {
        return status.active !== null && same(status.active.sha256, plan.manifest.sha256);
    }

    /** After the commit went out: connects, checks Hello, and reads GetObjectStatus. A lost link
     * and a cancel are thrown, for the caller's loop. Any other failure before the status arrives
     * is returned as words, since nothing authoritative has been heard: a device that is not this
     * plan's Gauge, a version it does not share, a refusal, an answer that does not decode. The
     * first Gauge may have activated the bundle either way, so the caller reports the commit
     * unconfirmed, never refused. */
    async #status_after_commit(plan: InstallPlan): Promise<{ status: GetObjectStatusResponse } | { unconfirmed: string }> {
        try {
            this.#check_identity(await this.connect(), plan);
            return { status: await this.get_object_status(OBJECT_TYPE.DISPLAY_BUNDLE) };
        } catch (error: unknown) {
            if (error instanceof LinkLostError || error instanceof InstallCancelledError) {
                throw error;
            }
            return { unconfirmed: after_commit_reason(error) };
        }
    }

    /** docs/17 step 7: reconnect, and let Hello and GetObjectStatus say what is active. */
    async #confirm(plan: InstallPlan, commit: CommitObjectTransferResponse, resumed: boolean, reconnects: number): Promise<InstallOutcome> {
        await this.close();
        for (let attempt = 0; ; attempt += 1) {
            let found: { status: GetObjectStatusResponse } | { unconfirmed: string };
            try {
                await this.#sleep(this.#options.reconnect_delay_ms);
                found = await this.#status_after_commit(plan);
            } catch (error: unknown) {
                if (!(error instanceof LinkLostError)) {
                    throw error;
                }
                await this.close();
                if (this.#silent_too_long()) {
                    return { kind: "committed_unconfirmed", commit, reason: this.#silence_error().message };
                }
                if (attempt + 1 >= this.#options.reconnect_attempts) {
                    return { kind: "committed_unconfirmed", commit, reason: error.message };
                }
                continue;
            }
            if ("unconfirmed" in found) {
                this.#options.report(`not confirmed: ${found.unconfirmed}`);
                return { kind: "committed_unconfirmed", commit, reason: found.unconfirmed };
            }
            // This plan's Gauge, by its Hello, answered GetObjectStatus: what it says is final.
            const status = found.status;
            if (!this.#holds(status, plan)) {
                throw new InstallRefusedError(
                    "NOT_CONFIRMED",
                    `after the restart the Gauge runs ${status.active === null ? "no installed layout" : hex(status.active.sha256)}` +
                        (status.boot_detail === "" ? "" : `, because ${status.boot_detail}`)
                );
            }
            this.#options.report("confirmed by the reconnecting Gauge");
            return { kind: "installed", status, resumed, reconnects };
        }
    }

    /** The whole install, reconnecting across cable bumps and the restart it causes. */
    async install(plan: InstallPlan): Promise<InstallOutcome> {
        this.#last_heard_ms = performance.now();
        let reconnects = 0;
        let resumed = false;
        let preflight_done = false;
        let commit_sent = false;
        for (;;) {
            try {
                this.#stop_if_cancelled();
                let pending: Uint8Array = new Uint8Array(0);
                if (!this.#connected) {
                    if (commit_sent) {
                        // The commit's answer was lost. This plan's Gauge's own report decides;
                        // until it has answered, nothing does.
                        const found = await this.#status_after_commit(plan);
                        if ("unconfirmed" in found) {
                            this.#options.report(`not confirmed: ${found.unconfirmed}`);
                            return { kind: "committed_unconfirmed", commit: null, reason: found.unconfirmed };
                        }
                        if (this.#holds(found.status, plan)) {
                            return { kind: "installed", status: found.status, resumed, reconnects };
                        }
                        // Not active: the commit never took effect, and the transfer resumes.
                        commit_sent = false;
                    } else {
                        this.#check_identity(await this.connect(), plan);
                    }
                    if (preflight_done) {
                        // Mid-transfer: resume from the device's staging, if it is this plan's.
                        pending = plan.transaction_id;
                    }
                } else {
                    this.#check_identity(this.#client.device as HelloResponse, plan);
                }
                if (!preflight_done) {
                    const objects = await this.#preflight(plan);
                    if (this.#holds(objects, plan)) {
                        this.#options.report("the layout is already installed");
                        return { kind: "already_installed", status: objects };
                    }
                    pending = objects.pending_transaction_id;
                    preflight_done = true;
                }
                resumed = (await this.#transfer(plan, pending)) || resumed;
                commit_sent = true;
                let committed: CommitObjectTransferResponse;
                try {
                    committed = await this.#commit(plan);
                } catch (error: unknown) {
                    // A refusal is the Gauge's own answer, and a lost link is retried below. An
                    // answer that cannot be read - another version, one that does not decode -
                    // says nothing about what the Gauge did with the commit.
                    if (error instanceof LinkLostError || error instanceof InstallCancelledError ||
                        error instanceof DeviceRefusedError || error instanceof InstallRefusedError) {
                        throw error;
                    }
                    const reason = `the commit's answer could not be read: ${error instanceof Error ? error.message : String(error)}`;
                    this.#options.report(`not confirmed: ${reason}`);
                    return { kind: "committed_unconfirmed", commit: null, reason };
                }
                if (committed.reboot_required) {
                    return await this.#confirm(plan, committed, resumed, reconnects);
                }
                // Already active: no slot was written and there is no restart to wait for.
                const status = await this.get_object_status(OBJECT_TYPE.DISPLAY_BUNDLE);
                if (!this.#holds(status, plan)) {
                    throw new InstallRefusedError("NOT_CONFIRMED", "the commit said already active, and GetObjectStatus does not");
                }
                return { kind: "installed", status, resumed, reconnects };
            } catch (error: unknown) {
                if (!(error instanceof LinkLostError)) {
                    throw error;
                }
                reconnects += 1;
                const gave_up = this.#silent_too_long()
                    ? this.#silence_error()
                    : reconnects > this.#options.reconnect_attempts ? error : null;
                if (gave_up !== null) {
                    if (commit_sent) {
                        // The commit went out and nothing since says what the Gauge did with it:
                        // it may have activated the bundle, so this is never "not installed".
                        return { kind: "committed_unconfirmed", commit: null, reason: gave_up.message };
                    }
                    throw gave_up;
                }
                this.#options.report(`link lost (${error.message}); reconnecting`);
                await this.close();
                await this.#sleep(this.#options.reconnect_delay_ms);
            }
        }
    }

    async #commit(plan: InstallPlan): Promise<CommitObjectTransferResponse> {
        try {
            return await this.commit_transfer(plan.transaction_id, plan.manifest.sha256, plan.manifest.encoded_size);
        } catch (error: unknown) {
            if (!(error instanceof DeviceRefusedError)) {
                throw error;
            }
            // D-090 part 1: the detail is read only with its status.
            if (error.status === STATUS_CODE.INTERNAL_ERROR && error.detail_code === DETAIL_CODE.CONFIGURATION_STORE_FAILED) {
                // docs/17: after a store failure the Console trusts GetObjectStatus.
                const status = await this.get_object_status(OBJECT_TYPE.DISPLAY_BUNDLE);
                throw new InstallRefusedError(
                    "STORE_FAILED",
                    `the Gauge could not store the layout and runs ${status.active === null ? "no installed layout" : hex(status.active.sha256)}`
                );
            }
            // D-090: whether staging survived is read, never inferred from the code. Several
            // refusals share a detail, and a retried commit may be answered from the cache.
            throw new ObjectCommitRefusedError(
                { status: error.status, detail_code: error.detail_code, human_detail: error.human_detail },
                await this.#still_staged(plan)
            );
        }
    }

    /** Whether the Gauge still stages this plan's transaction, or null when it does not say. */
    async #still_staged(plan: InstallPlan): Promise<boolean | null> {
        try {
            const staged = await this.get_transfer_status();
            const kept = staged.transaction_active && same(staged.transaction_id, plan.transaction_id) &&
                same(staged.manifest_sha256, plan.manifest.sha256);
            this.#options.report(kept ? "the refused transaction is still staged" : "the refused transaction is no longer staged");
            return kept;
        } catch (error: unknown) {
            if (error instanceof InstallCancelledError) {
                throw error;
            }
            this.#options.report(`GetObjectTransferStatus after the refused commit failed: ${String(error)}`);
            return null;
        }
    }

    /** What the Gauge is showing: connects if needed, then reads its object status. */
    async layout_status(): Promise<{ device: HelloResponse; status: GetObjectStatusResponse }> {
        const device = this.#connected && this.#client.device !== null ? this.#client.device : await this.connect();
        return { device, status: await this.get_object_status(OBJECT_TYPE.DISPLAY_BUNDLE) };
    }
}

/** Why a commit stays unconfirmed when the reconnect after it failed without a lost link. */
const after_commit_reason = (error: unknown): string => {
    if (error instanceof InstallRefusedError) {
        return error.refusal === "WRONG_DEVICE" || error.refusal === "WRONG_HARDWARE" || error.refusal === "NOT_A_GAUGE"
            ? `another device answered: ${error.message}`
            : `the device that answered cannot confirm it: ${error.message}`;
    }
    if (error instanceof NotProductPortError) {
        return `another device answered: ${error.message}`;
    }
    if (error instanceof VersionMismatchError) {
        return `the device that answered refused the protocol version: ${error.message}`;
    }
    if (error instanceof DeviceRefusedError) {
        return `the device that answered refused: ${error.message}`;
    }
    return `the reconnect failed: ${error instanceof Error ? error.message : String(error)}`;
};

/** The decoded preamble decides (D-083): any status but OK is a refusal, and an answer that does
 * not decode is a failure, never a success. */
const accept = <T extends { status: ResponseStatus }>(what: string, decoded: T | null): T => {
    if (decoded === null) {
        throw new Error(`${what}: undecodable response`);
    }
    if (decoded.status.status !== STATUS_CODE.OK) {
        throw new DeviceRefusedError(what, decoded.status);
    }
    return decoded;
};
