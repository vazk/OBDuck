// Test support: a Hub, Gauge or Bridge simulated in memory behind a `DeviceLink`.
//
// It speaks the real framing through the Console's own encoders and keeps just enough state to
// run a whole provisioning transaction and a telemetry subscription: it adopts the manifest's
// identity on commit, as a factory device does (D-068), drops staging on a commit whose bytes
// fail verification (D-085), refuses a different pending transaction unless told to replace it,
// and refuses a subscription naming another dictionary than its bundle's, or any subscription
// while it holds no valid configuration. Its refusals carry the status and detail docs/17's
// Refusal codes give the firmware's (D-090), because the Console's handling is tested against
// them. It is a test double,
// not a specification: the firmware's real behaviour is what `provision_e2e.test.ts` proves
// against the actual dispatcher. Nothing in the application imports it.

import { createHash } from "node:crypto";

import { encode_record, make_header, RecordReader } from "../protocol/framing";
import { ProvisioningBundle } from "../protocol/generated/provisioning";
import {
    decode_abort_provision_request,
    decode_begin_provision_request,
    decode_commit_provision_request,
    decode_subscribe_telemetry_request,
    decode_write_provision_chunk_request,
    encode_abort_provision_response,
    encode_begin_provision_response,
    encode_commit_provision_response,
    encode_get_provision_status_response,
    encode_hello_response,
    encode_subscribe_telemetry_response,
    encode_telemetry_event,
    encode_unsubscribe_telemetry_response,
    encode_write_provision_chunk_response
} from "../protocol/messages";
import type { ResponseStatus, TelemetryEvent } from "../protocol/messages";
import {
    DETAIL_CODE,
    DEVICE_ROLE,
    FLAG_EVENT,
    FLAG_RESPONSE,
    MESSAGE_TYPE,
    PROTOCOL_MAJOR,
    PROTOCOL_MINOR,
    PROVISIONING_STATE,
    STATUS_CODE
} from "../protocol/usb_constants";
import type { DeviceLink, LinkHandlers } from "./provision_session";

const OK: ResponseStatus = { status: STATUS_CODE.OK, detail_code: 0, human_detail: "" };

const sha256 = (bytes: Uint8Array): Uint8Array => Uint8Array.from(createHash("sha256").update(bytes).digest());

const same = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((byte, index) => byte === right[index]);

export interface SimulatedDeviceOptions {
    role: "hub" | "gauge" | "bridge";
    factory_mac: Uint8Array;
    hardware: string;
    /** Answers the SLCAN version query: the Hub's other interface. */
    answer_as_slcan: boolean;
    /** Never answers anything. */
    silent: boolean;
    /** Answers under this product-protocol major. */
    major: number;
    /** Refuses the next commit with this status, after examining the bytes (D-085: drops staging). */
    refuse_next_commit: ResponseStatus | null;
}

const KIND: Record<SimulatedDeviceOptions["role"], number> = {
    hub: DEVICE_ROLE.HUB,
    gauge: DEVICE_ROLE.GAUGE,
    bridge: DEVICE_ROLE.BRIDGE
};

export class SimulatedDevice implements DeviceLink {
    readonly options: SimulatedDeviceOptions;
    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };
    #reader = new RecordReader();
    #open = false;
    #plugged = true;

    device_id: Uint8Array = new Uint8Array(0);
    project_id: Uint8Array = new Uint8Array(0);
    revision = 0;
    /** The bundle the device last activated, for a test to decode. */
    active_bundle: Uint8Array | null = null;
    pending: { id: Uint8Array; sha256: Uint8Array; size: number; staged: Uint8Array } | null = null;
    subscribed = false;
    /** SubscribeTelemetry requests received, every one. */
    subscriptions = 0;
    /** When set, a subscribe answer names this dictionary hash instead of the bundle's. */
    subscribe_answer_sha256: Uint8Array | null = null;
    commits = 0;
    /** Reports FAULTED (D-087): its stored configuration failed validation at boot. A commit clears it. */
    faulted = false;
    begins: { transaction_id: Uint8Array; replace_pending: boolean }[] = [];
    /** AbortProvision requests received, by the transaction each named. */
    aborts: Uint8Array[] = [];

    constructor(options: Partial<SimulatedDeviceOptions> = {}) {
        this.options = {
            role: "gauge",
            factory_mac: Uint8Array.of(0x02, 0x11, 0x22, 0x33, 0x44, 0x55),
            hardware: "sim-hw",
            answer_as_slcan: false,
            silent: false,
            major: PROTOCOL_MAJOR,
            refuse_next_commit: null,
            ...options
        };
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
    }

    open(): Promise<void> {
        if (!this.#plugged) {
            return Promise.reject(new Error("no such port"));
        }
        this.#open = true;
        this.#reader = new RecordReader();
        return Promise.resolve();
    }

    close(): Promise<void> {
        this.#open = false;
        this.subscribed = false;
        return Promise.resolve();
    }

    /** The cable comes out: the link dies and the port stays away until `plug()`. */
    pull_cable(): void {
        this.#plugged = false;
        this.subscribed = false;
        if (this.#open) {
            this.#open = false;
            queueMicrotask(() => {
                this.#handlers.lost();
            });
        }
    }

    plug(): void {
        this.#plugged = true;
    }

    /** The dictionary text the active bundle carries, or null before one. */
    get dictionary(): Uint8Array | null {
        return this.active_bundle === null ? null : ProvisioningBundle.decode(this.active_bundle).signal_dictionary;
    }

    /** Sends one telemetry event if subscribed; the dictionary hash is the device's own unless given. */
    send_telemetry(event: Omit<TelemetryEvent, "dictionary_sha256">, dictionary_sha256: Uint8Array | null = null): void {
        const dictionary = this.dictionary;
        if (!this.subscribed || !this.#open || dictionary === null) {
            return;
        }
        const payload = encode_telemetry_event({ ...event, dictionary_sha256: dictionary_sha256 ?? sha256(dictionary) });
        if (payload === null) {
            throw new Error("the simulated event does not encode");
        }
        this.#send(MESSAGE_TYPE.TELEMETRY_EVENT, 0, FLAG_EVENT, payload);
    }

    write(bytes: Uint8Array): Promise<void> {
        if (!this.#open) {
            return Promise.reject(new Error("the port is not open"));
        }
        if (this.options.silent) {
            return Promise.resolve();
        }
        if (bytes.length === 2 && bytes[0] === 0x56 && bytes[1] === 0x0d) {
            if (this.options.answer_as_slcan) {
                queueMicrotask(() => {
                    this.#handlers.data(Uint8Array.from([0x56, 0x30, 0x31, 0x30, 0x31, 0x0d]));
                });
            }
            return Promise.resolve();
        }
        if (this.options.answer_as_slcan) {
            return Promise.resolve();
        }
        for (const outcome of this.#reader.push_chunk(bytes)) {
            if (outcome.status === "record" && outcome.validation.header !== null) {
                const header = outcome.validation.header;
                this.#handle(header.message_type, header.request_id, outcome.validation.payload);
            }
        }
        return Promise.resolve();
    }

    #send(message_type: number, request_id: number, flags: number, payload: Uint8Array): void {
        const record = encode_record(
            make_header({ major: this.options.major, minor: PROTOCOL_MINOR, message_type, flags, request_id, payload_length: payload.length }),
            payload
        );
        if (record !== null) {
            queueMicrotask(() => {
                if (this.#open) {
                    this.#handlers.data(record);
                }
            });
        }
    }

    #reply(message_type: number, request_id: number, payload: Uint8Array): void {
        this.#send(message_type, request_id, FLAG_RESPONSE, payload);
    }

    #handle(message_type: number, request_id: number, payload: Uint8Array): void {
        switch (message_type) {
            case MESSAGE_TYPE.HELLO:
                this.#reply(message_type, request_id, encode_hello_response({
                    status: OK,
                    device_kind: KIND[this.options.role],
                    hardware_revision: this.options.hardware,
                    firmware_version: "sim",
                    supported: { min_major: this.options.major, max_major: this.options.major, max_minor: PROTOCOL_MINOR },
                    provisioning_state: this.pending !== null
                        ? PROVISIONING_STATE.PENDING_TRANSACTION
                        : this.faulted
                          ? PROVISIONING_STATE.FAULTED
                          : this.revision > 0 ? PROVISIONING_STATE.PROVISIONED : PROVISIONING_STATE.FACTORY,
                    factory_wifi_mac: this.options.factory_mac,
                    device_id: this.device_id,
                    project_id: this.project_id,
                    project_revision: this.revision,
                    limits: {
                        max_record_payload: 2048,
                        max_provision_chunk: 1024,
                        max_bundle_bytes: 16384,
                        max_pipelined_requests: 1,
                        max_telemetry_signals: 16
                    },
                    pending_transaction_id: this.pending?.id ?? new Uint8Array(0)
                }));
                return;
            case MESSAGE_TYPE.BEGIN_PROVISION: {
                const begin = decode_begin_provision_request(payload);
                if (begin === null || begin.manifest === null) {
                    return;
                }
                this.begins.push({ transaction_id: begin.transaction_id, replace_pending: begin.replace_pending });
                const resuming = this.pending !== null && same(this.pending.id, begin.transaction_id);
                if (this.pending !== null && !resuming && !begin.replace_pending) {
                    this.#reply(message_type, request_id, encode_begin_provision_response({
                        status: { status: STATUS_CODE.BUSY, detail_code: DETAIL_CODE.TRANSACTION_BUSY, human_detail: "" },
                        transaction_id: begin.transaction_id,
                        next_offset: 0,
                        max_chunk_bytes: 1024,
                        resumed: false
                    }));
                    return;
                }
                if (!resuming) {
                    this.pending = {
                        id: begin.transaction_id,
                        sha256: begin.manifest.sha256,
                        size: begin.manifest.encoded_size,
                        staged: new Uint8Array(0)
                    };
                    this.#adopting = { device_id: begin.manifest.target_device_id, project_id: begin.manifest.project_id, revision: begin.manifest.project_revision };
                }
                this.#reply(message_type, request_id, encode_begin_provision_response({
                    status: OK,
                    transaction_id: begin.transaction_id,
                    next_offset: this.pending?.staged.length ?? 0,
                    max_chunk_bytes: 1024,
                    resumed: resuming
                }));
                return;
            }
            case MESSAGE_TYPE.ABORT_PROVISION: {
                const abort = decode_abort_provision_request(payload);
                if (abort === null) {
                    return;
                }
                this.aborts.push(abort.transaction_id);
                const cleared = this.pending !== null && same(this.pending.id, abort.transaction_id);
                if (cleared) {
                    this.pending = null;
                    this.#adopting = null;
                }
                this.#reply(message_type, request_id, encode_abort_provision_response({ status: OK, staging_cleared: cleared }));
                return;
            }
            case MESSAGE_TYPE.WRITE_PROVISION_CHUNK: {
                const chunk = decode_write_provision_chunk_request(payload);
                if (chunk === null) {
                    return;
                }
                if (this.pending === null) {
                    this.#reply(message_type, request_id, encode_write_provision_chunk_response({
                        status: { status: STATUS_CODE.NOT_FOUND, detail_code: DETAIL_CODE.NO_TRANSACTION, human_detail: "" },
                        next_offset: 0,
                        duplicate_accepted: false
                    }));
                    return;
                }
                const staged = this.pending.staged;
                if (chunk.offset === staged.length) {
                    const combined = new Uint8Array(staged.length + chunk.data.length);
                    combined.set(staged);
                    combined.set(chunk.data, staged.length);
                    this.pending.staged = combined;
                }
                this.#reply(message_type, request_id, encode_write_provision_chunk_response({
                    status: OK,
                    next_offset: this.pending.staged.length,
                    duplicate_accepted: false
                }));
                return;
            }
            case MESSAGE_TYPE.GET_PROVISION_STATUS:
                this.#reply(message_type, request_id, encode_get_provision_status_response({
                    status: OK,
                    transaction_active: this.pending !== null,
                    transaction_id: this.pending?.id ?? new Uint8Array(0),
                    manifest_sha256: this.pending?.sha256 ?? new Uint8Array(0),
                    next_offset: this.pending?.staged.length ?? 0,
                    declared_size: this.pending?.size ?? 0
                }));
                return;
            case MESSAGE_TYPE.COMMIT_PROVISION: {
                const commit = decode_commit_provision_request(payload);
                if (commit === null) {
                    return;
                }
                if (this.pending === null) {
                    this.#reply(message_type, request_id, encode_commit_provision_response({
                        status: { status: STATUS_CODE.NOT_FOUND, detail_code: DETAIL_CODE.NO_TRANSACTION, human_detail: "" },
                        activated_project_revision: 0,
                        reboot_required: false,
                        already_active: false
                    }));
                    return;
                }
                const refusal = this.options.refuse_next_commit;
                const verified = same(sha256(this.pending.staged), this.pending.sha256);
                if (refusal !== null || !verified) {
                    this.options.refuse_next_commit = null;
                    // D-085: bytes that fail verification drop staging.
                    this.pending = null;
                    this.#reply(message_type, request_id, encode_commit_provision_response({
                        status: refusal ?? { status: STATUS_CODE.INTEGRITY_FAILED, detail_code: DETAIL_CODE.DIGEST_MISMATCH, human_detail: "STAGED_BYTES_MISMATCH" },
                        activated_project_revision: 0,
                        reboot_required: false,
                        already_active: false
                    }));
                    return;
                }
                this.commits += 1;
                this.faulted = false;
                this.active_bundle = this.pending.staged;
                this.pending = null;
                if (this.#adopting !== null) {
                    this.device_id = this.#adopting.device_id;
                    this.project_id = this.#adopting.project_id;
                    this.revision = this.#adopting.revision;
                }
                this.#reply(message_type, request_id, encode_commit_provision_response({
                    status: OK,
                    activated_project_revision: this.revision,
                    reboot_required: false,
                    already_active: false
                }));
                return;
            }
            case MESSAGE_TYPE.SUBSCRIBE_TELEMETRY: {
                const request = decode_subscribe_telemetry_request(payload);
                const dictionary = this.dictionary;
                if (request === null) {
                    return;
                }
                this.subscriptions += 1;
                // D-090 rows S3 then S2: no valid configuration, then another dictionary.
                const configured = dictionary !== null && this.revision > 0 && !this.faulted;
                const matches = configured && same(sha256(dictionary), request.expected_dictionary_sha256);
                this.subscribed = matches;
                this.#reply(message_type, request_id, encode_subscribe_telemetry_response({
                    status: matches
                        ? OK
                        : configured
                          ? { status: STATUS_CODE.INTEGRITY_FAILED, detail_code: DETAIL_CODE.DICTIONARY_MISMATCH, human_detail: "" }
                          : { status: STATUS_CODE.WRONG_STATE, detail_code: DETAIL_CODE.NONE, human_detail: "" },
                    granted_hz: matches ? Math.min(request.requested_hz, 20) : 0,
                    dictionary_sha256: this.subscribe_answer_sha256 ?? (dictionary === null ? new Uint8Array(0) : sha256(dictionary)),
                    max_signals_per_event: 16
                }));
                return;
            }
            case MESSAGE_TYPE.UNSUBSCRIBE_TELEMETRY:
                this.subscribed = false;
                this.#reply(message_type, request_id, encode_unsubscribe_telemetry_response({ status: OK, was_subscribed: true }));
                return;
            default:
                return;
        }
    }

    #adopting: { device_id: Uint8Array; project_id: Uint8Array; revision: number } | null = null;
}
