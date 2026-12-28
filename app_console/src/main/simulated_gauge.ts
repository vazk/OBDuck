// Test support: a Gauge that answers the typed object transfer, behind a `DeviceLink`.
//
// It wraps a `SimulatedDevice` with the Gauge's role, which answers Hello and provisioning, and
// adds what step 7b needs (docs/17 § "Object transfer and layout install"): `GetStatus` with the
// dictionary its provisioning bundle carries, `GetObjectStatus` with two display slots and a boot
// outcome, one object staging slot of its own, `BeginObjectTransfer`, `WriteObjectChunk`,
// `GetObjectTransferStatus`, `CommitObjectTransfer` with D-085's staging rules, an abort, and
// `IdentifyGauge`. An accepted commit persists the bundle to the slot not in use and restarts
// once its answer is queued. It decodes a staged bundle, display bundle format 2 (D-100), to check
// its format, target, panel and dictionary, as the firmware's activator does; that decoding is the
// test double's, never the application's. It lists format 2 in GetObjectStatus, or the formats a
// test gives it, so a test can stand up a Gauge whose firmware still runs format 1.
//
// Knobs let a test pull the cable after a chunk, stall the chunk answers, refuse the next commit,
// fail the next commit's staging read, fail the next slot write, spoil the newest slot so the next boot falls back, or build the Gauge
// with firmware that has no object service at all. `SilentAfterCommitLink` puts it behind a link
// that loses the commit's answer and everything after it.
//
// Its refusals are docs/17 § "Refusal codes" as D-090 settles them, in the order the tables list:
// a chunk with nothing staged is NOT_FOUND, a manifest of zero bytes MALFORMED_PAYLOAD, a commit
// naming another size DECLARED_SIZE_MISMATCH before the transfer's completeness, and an identifier
// of the wrong length INVALID_IDENTIFIER in a chunk, a commit and an abort. A Begin resumes only
// the same transaction with an identical manifest. A FACTORY or FAULTED Gauge renders nothing, so
// GetObjectStatus reports no built-in layout and no boot outcome.
//
// It is a test double, not a specification: `usb_object_exchanges_v1.json` pins the firmware's
// real behaviour in both endpoints. Nothing in the application imports it.

import { createHash } from "node:crypto";

import { encode_record, make_header, RecordReader } from "../protocol/framing";
import { DisplayBundleV2 } from "../protocol/generated/display";
import { WIRE_DISPLAY_UNIT, WIRE_GAUGE_STYLE, WIRE_VALUE_FONT } from "../display_studio/domain/gauge_enums";
import * as pb from "../protocol/generated/usb";
import { encode_get_status_response } from "../protocol/messages";
import type { ResponseStatus } from "../protocol/messages";
import type { ObjectManifest } from "../protocol/object_messages";
import {
    decode_abort_object_transfer_request,
    decode_begin_object_transfer_request,
    decode_commit_object_transfer_request,
    decode_get_object_status_request,
    decode_identify_gauge_request,
    decode_write_object_chunk_request
} from "../protocol/object_messages";
import {
    DETAIL_CODE,
    FLAG_REQUEST,
    FLAG_RESPONSE,
    MAX_IDENTIFY_DURATION_MS,
    MESSAGE_TYPE,
    OBJECT_BOOT_OUTCOME,
    OBJECT_TYPE,
    PROTOCOL_MAJOR,
    PROTOCOL_MINOR,
    PROVISIONING_STATE,
    STATUS_CODE
} from "../protocol/usb_constants";
import type { DeviceLink, LinkHandlers } from "../provisioning/provision_session";
import { SimulatedDevice } from "../provisioning/simulated_device";
import type { SimulatedDeviceOptions } from "../provisioning/simulated_device";

const OK: ResponseStatus = { status: STATUS_CODE.OK, detail_code: 0, human_detail: "" };

const refusal = (status: number, detail_code: number, human_detail = ""): ResponseStatus => ({ status, detail_code, human_detail });

const sha256 = (bytes: Uint8Array): Uint8Array => Uint8Array.from(createHash("sha256").update(bytes).digest());

const same = (left: Uint8Array, right: Uint8Array): boolean =>
    left.length === right.length && left.every((byte, index) => byte === right[index]);

const same_manifest = (left: ObjectManifest, right: ObjectManifest): boolean =>
    same(left.object_id, right.object_id) && left.object_type === right.object_type &&
    same(left.target_device_id, right.target_device_id) && left.target_hw === right.target_hw &&
    left.format_version === right.format_version && left.encoded_size === right.encoded_size &&
    left.decoded_size_limit === right.decoded_size_limit && same(left.sha256, right.sha256);

/** Every transaction ID is 16 bytes (docs/17); any other length is INVALID_IDENTIFIER. */
const TRANSACTION_ID_BYTES = 16;

const OBJECT_TYPES = new Set<number>([
    MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER,
    MESSAGE_TYPE.WRITE_OBJECT_CHUNK,
    MESSAGE_TYPE.GET_OBJECT_TRANSFER_STATUS,
    MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER,
    MESSAGE_TYPE.ABORT_OBJECT_TRANSFER,
    MESSAGE_TYPE.GET_OBJECT_STATUS,
    MESSAGE_TYPE.IDENTIFY_GAUGE
]);

interface Slot {
    bytes: Uint8Array;
    sha256: Uint8Array;
    format_version: number;
    sequence: number;
    /** Spoiled by a test: the boot selection refuses it. */
    refused_detail: string | null;
}

interface Staging {
    transaction_id: Uint8Array;
    /** The whole manifest Begin named: a resume must name the identical one. */
    manifest: ObjectManifest;
    sha256: Uint8Array;
    size: number;
    format_version: number;
    staged: Uint8Array;
    last_chunk: { offset: number; data: Uint8Array } | null;
}

export interface SimulatedGaugeOptions extends Partial<SimulatedDeviceOptions> {
    /** `obduck.display.DisplayProfile`; 0: the display did not start. */
    panel?: number;
    max_chunk_bytes?: number;
    max_encoded_bytes?: number;
    /** False: firmware built without an object service, which answers the family UNSUPPORTED. */
    object_service?: boolean;
    /** The bundle formats GetObjectStatus lists and Begin takes; format 2 alone by default. */
    supported_formats?: number[];
}

export class SimulatedGauge implements DeviceLink {
    readonly device: SimulatedDevice;
    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };
    #reader = new RecordReader();
    #open = false;
    #hello_done = false;
    #sequence = 0;

    panel: number;
    max_chunk_bytes: number;
    max_encoded_bytes: number;
    object_service: boolean;
    supported_formats: number[];
    slots: [Slot | null, Slot | null] = [null, null];
    /** The slot the last boot selected, or null for the built-in layout. */
    active_slot: 0 | 1 | null = null;
    boot_outcome: number = OBJECT_BOOT_OUTCOME.NONE;
    boot_detail = "";
    staging: Staging | null = null;
    identify_until_ms = 0;
    /** Every object-family request, by message type, in order. */
    received: number[] = [];
    /** Chunk data sizes, in order. */
    chunk_sizes: number[] = [];
    commits = 0;
    restarts = 0;

    /** After this many accepted chunks the cable comes out instead of the answer. */
    pull_cable_after_chunks: number | null = null;
    /** How long a pulled cable stays out; null: until `plug()`. */
    replug_after_ms: number | null = 20;
    /** After this many accepted chunks no chunk is answered any more. */
    stall_after_chunks: number | null = null;
    /** Called each time a chunk is accepted and left unanswered, so a test waits for the stall
     * itself instead of for a time. */
    on_stall: (() => void) | null = null;
    /** Refuses the next commit with this status. `keep_staging` as docs/17's table says for it. */
    refuse_next_commit: { status: ResponseStatus; keep_staging: boolean } | null = null;
    /** The dictionary hash the Gauge holds instead of its bundle's, as after another project's
     * provisioning. */
    holds_other_dictionary: Uint8Array | null = null;
    /** The next slot write fails: `CONFIGURATION_STORE_FAILED`, staging dropped. */
    fail_next_store = false;
    /** The next commit's read of the staged bytes fails before they are hashed: `INTERNAL_ERROR`
     * (`NONE`, `STAGING_READ_FAILED`), and staging is kept, since nothing examined them (D-085). */
    fail_next_staging_read = false;
    /** Answers the next request of this type with this preamble alone, and changes nothing. */
    refuse_next: { message_type: number; status: ResponseStatus } | null = null;
    #chunks_accepted = 0;

    constructor(options: SimulatedGaugeOptions = {}) {
        const { panel, max_chunk_bytes, max_encoded_bytes, object_service, supported_formats, ...device } = options;
        this.device = new SimulatedDevice({ role: "gauge", hardware: "waveshare-amoled-143", ...device });
        this.panel = panel ?? 2;
        this.max_chunk_bytes = max_chunk_bytes ?? 512;
        this.max_encoded_bytes = max_encoded_bytes ?? 16384;
        this.object_service = object_service ?? true;
        this.supported_formats = supported_formats ?? [2];
    }

    // --- DeviceLink ------------------------------------------------------------------------------

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
        this.device.set_handlers({
            data: (chunk) => {
                this.#handlers.data(chunk);
            },
            lost: () => {
                this.#open = false;
                this.#handlers.lost();
            }
        });
    }

    async open(): Promise<void> {
        await this.device.open();
        this.#open = true;
        this.#hello_done = false;
        this.#reader = new RecordReader();
    }

    async close(): Promise<void> {
        this.#open = false;
        await this.device.close();
    }

    async write(bytes: Uint8Array): Promise<void> {
        await this.device.write(bytes);
        for (const outcome of this.#reader.push_chunk(bytes)) {
            const header = outcome.validation.header;
            if (outcome.status !== "record" || header === null) {
                continue;
            }
            if (header.message_type === MESSAGE_TYPE.HELLO) {
                this.#hello_done = true;
            } else if (header.message_type === MESSAGE_TYPE.GET_STATUS) {
                this.#get_status(header.request_id);
            } else if (OBJECT_TYPES.has(header.message_type)) {
                this.received.push(header.message_type);
                this.#object(header.message_type, header.request_id, outcome.validation.payload);
            }
        }
    }

    pull_cable(): void {
        this.#open = false;
        this.device.pull_cable();
    }

    plug(): void {
        this.device.plug();
    }

    // --- the Gauge's state, for a test -----------------------------------------------------------

    get active(): Slot | null {
        return this.active_slot === null ? null : this.slots[this.active_slot];
    }

    get previous(): Slot | null {
        if (this.active_slot === null) {
            return null;
        }
        const other = this.slots[this.active_slot === 0 ? 1 : 0];
        return other !== null && other.refused_detail === null ? other : null;
    }

    /** The newest slot will be refused at the next boot, which falls back to the other. */
    spoil_newest(detail: string): void {
        const newest = this.#newest();
        if (newest !== null) {
            const slot = this.slots[newest];
            if (slot !== null) {
                slot.refused_detail = detail;
            }
        }
    }

    /** The Gauge restarts from what it persisted: the boot selection runs again. */
    restart(): void {
        this.restarts += 1;
        this.#boot_select();
        this.identify_until_ms = 0;
        this.pull_cable();
        if (this.replug_after_ms !== null) {
            setTimeout(() => {
                this.plug();
            }, this.replug_after_ms);
        }
    }

    #newest(): 0 | 1 | null {
        const [a, b] = this.slots;
        if (a === null && b === null) {
            return null;
        }
        if (a === null) {
            return 1;
        }
        if (b === null) {
            return 0;
        }
        return a.sequence > b.sequence ? 0 : 1;
    }

    #boot_select(): void {
        const newest = this.#newest();
        if (newest === null) {
            this.active_slot = null;
            this.boot_outcome = OBJECT_BOOT_OUTCOME.NONE;
            this.boot_detail = "";
            return;
        }
        const first = this.slots[newest];
        if (first !== null && first.refused_detail === null) {
            this.active_slot = newest;
            this.boot_outcome = OBJECT_BOOT_OUTCOME.ACTIVE;
            this.boot_detail = "";
            return;
        }
        const other = newest === 0 ? 1 : 0;
        const second = this.slots[other];
        this.boot_detail = first?.refused_detail ?? "";
        if (second !== null && second.refused_detail === null) {
            this.active_slot = other;
            this.boot_outcome = OBJECT_BOOT_OUTCOME.FELL_BACK;
        } else {
            this.active_slot = null;
            this.boot_outcome = OBJECT_BOOT_OUTCOME.REFUSED;
        }
    }

    #dictionary_sha256(): Uint8Array {
        if (this.holds_other_dictionary !== null) {
            return this.holds_other_dictionary;
        }
        const dictionary = this.device.dictionary;
        return dictionary === null ? new Uint8Array(32) : sha256(dictionary);
    }

    #provisioned(): boolean {
        return this.device.revision > 0 && !this.device.faulted;
    }

    // --- answers -----------------------------------------------------------------------------------

    #send(message_type: number, request_id: number, payload: Uint8Array): void {
        const record = encode_record(
            make_header({ major: PROTOCOL_MAJOR, minor: PROTOCOL_MINOR, message_type, flags: FLAG_RESPONSE, request_id, payload_length: payload.length }),
            payload
        );
        if (record === null) {
            throw new Error("the simulated Gauge's answer does not frame");
        }
        queueMicrotask(() => {
            if (this.#open) {
                this.#handlers.data(record);
            }
        });
    }

    #get_status(request_id: number): void {
        this.#send(MESSAGE_TYPE.GET_STATUS, request_id, encode_get_status_response({
            status: OK,
            report: {
                project_id: this.device.project_id,
                hub_device_id: new Uint8Array(16),
                project_revision: this.device.revision,
                state_revision: 0,
                boot_nonce: new Uint8Array(16).fill(0x42),
                can_mode: 0,
                streaming: false,
                logging: false,
                storage_fault: false,
                configuration_fault: this.device.faulted,
                dictionary_sha256: this.#dictionary_sha256(),
                last_error: 0,
                fw_version: "sim-gauge",
                uptime_us: 1
            },
            telemetry_subscription_active: false,
            log_read_session_active: false,
            provisioning_state: this.device.faulted ? PROVISIONING_STATE.FAULTED : this.#provisioned() ? PROVISIONING_STATE.PROVISIONED : PROVISIONING_STATE.FACTORY,
            pending_transaction_id: new Uint8Array(0)
        }));
    }

    #object(message_type: number, request_id: number, payload: Uint8Array): void {
        const answer = <T>(codec: { encode(message: T): { finish(): Uint8Array } }, message: T): void => {
            this.#send(message_type, request_id, codec.encode(message).finish());
        };
        const preamble_only = (status: ResponseStatus): void => {
            // A refusal is the response preamble alone (D-090).
            this.#send(message_type, request_id, pb.AbortObjectTransferResponse.encode({ status, staging_cleared: false }).finish());
        };
        if (!this.object_service) {
            preamble_only(refusal(STATUS_CODE.UNSUPPORTED, DETAIL_CODE.NOT_IMPLEMENTED_IN_THIS_BUILD));
            return;
        }
        const state_changing = message_type === MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER || message_type === MESSAGE_TYPE.WRITE_OBJECT_CHUNK ||
            message_type === MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER || message_type === MESSAGE_TYPE.ABORT_OBJECT_TRANSFER;
        if (state_changing && !this.#hello_done) {
            preamble_only(refusal(STATUS_CODE.WRONG_STATE, DETAIL_CODE.HELLO_REQUIRED));
            return;
        }
        if (this.refuse_next !== null && this.refuse_next.message_type === message_type) {
            const { status } = this.refuse_next;
            this.refuse_next = null;
            preamble_only(status);
            return;
        }
        switch (message_type) {
            case MESSAGE_TYPE.GET_OBJECT_STATUS: {
                const request = decode_get_object_status_request(payload);
                if (request === null) {
                    preamble_only(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD));
                    return;
                }
                if (request.object_type !== OBJECT_TYPE.DISPLAY_BUNDLE) {
                    preamble_only(refusal(STATUS_CODE.UNSUPPORTED, DETAIL_CODE.OBJECT_TYPE_UNSUPPORTED));
                    return;
                }
                // FACTORY or FAULTED: no valid configuration, so the Gauge renders nothing, not
                // even its built-in layout, and selected nothing at boot (docs/17 § At boot).
                const configured = this.#provisioned();
                const active = this.active;
                const previous = this.previous;
                const stored = (slot: Slot | null): pb.StoredObject | undefined =>
                    slot === null ? undefined : { sha256: slot.sha256, encoded_size: slot.bytes.length, format_version: slot.format_version };
                const active_dictionary = active === null ? null : DisplayBundleV2.decode(active.bytes).dictionary_sha256;
                answer(pb.GetObjectStatusResponse, {
                    status: OK,
                    object_type: OBJECT_TYPE.DISPLAY_BUNDLE as pb.GetObjectStatusResponse["object_type"],
                    supported_formats: [...this.supported_formats],
                    max_encoded_bytes: this.max_encoded_bytes,
                    active: stored(active),
                    previous: stored(previous),
                    boot_outcome: (configured ? this.boot_outcome : OBJECT_BOOT_OUTCOME.NONE) as pb.ObjectBootOutcome,
                    boot_detail: configured ? this.boot_detail : "",
                    display: {
                        display_profile: this.panel as pb.DisplayObjectStatus["display_profile"],
                        dictionary_current: active_dictionary !== null && same(active_dictionary, this.#dictionary_sha256()),
                        built_in_layout: configured && active === null,
                        // A simulated image draws every style, font and unit format 2 names,
                        // and the lamp's unspecified unit (D-100).
                        supported: {
                            gauge_styles: Object.values(WIRE_GAUGE_STYLE) as pb.DisplaySupport["gauge_styles"],
                            value_fonts: Object.values(WIRE_VALUE_FONT) as pb.DisplaySupport["value_fonts"],
                            display_units: [0, ...Object.values(WIRE_DISPLAY_UNIT)] as pb.DisplaySupport["display_units"]
                        }
                    },
                    pending_transaction_id: this.staging?.transaction_id ?? new Uint8Array(0)
                });
                return;
            }
            case MESSAGE_TYPE.IDENTIFY_GAUGE: {
                const request = decode_identify_gauge_request(payload);
                if (request === null) {
                    preamble_only(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD));
                    return;
                }
                if (this.panel === 0) {
                    preamble_only(refusal(STATUS_CODE.WRONG_STATE, DETAIL_CODE.DISPLAY_UNAVAILABLE));
                    return;
                }
                const duration_ms = Math.min(request.duration_ms, MAX_IDENTIFY_DURATION_MS);
                this.identify_until_ms = duration_ms === 0 ? 0 : Date.now() + duration_ms;
                answer(pb.IdentifyGaugeResponse, { status: OK, duration_ms });
                return;
            }
            case MESSAGE_TYPE.GET_OBJECT_TRANSFER_STATUS: {
                const staging = this.staging;
                answer(pb.GetObjectTransferStatusResponse, {
                    status: OK,
                    transaction_active: staging !== null,
                    transaction_id: staging?.transaction_id ?? new Uint8Array(0),
                    object_type: (staging === null ? 0 : OBJECT_TYPE.DISPLAY_BUNDLE) as pb.GetObjectTransferStatusResponse["object_type"],
                    manifest_sha256: staging?.sha256 ?? new Uint8Array(0),
                    next_offset: staging?.staged.length ?? 0,
                    declared_size: staging?.size ?? 0
                });
                return;
            }
            case MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER:
                this.#begin(payload, (status, extra) => {
                    answer(pb.BeginObjectTransferResponse, {
                        status,
                        transaction_id: extra?.transaction_id ?? new Uint8Array(0),
                        next_offset: extra?.next_offset ?? 0,
                        max_chunk_bytes: extra === null ? 0 : this.max_chunk_bytes,
                        resumed: extra?.resumed ?? false
                    });
                });
                return;
            case MESSAGE_TYPE.WRITE_OBJECT_CHUNK:
                this.#chunk(payload, preamble_only, (next_offset, duplicate_accepted) => {
                    answer(pb.WriteObjectChunkResponse, { status: OK, next_offset, duplicate_accepted });
                });
                return;
            case MESSAGE_TYPE.ABORT_OBJECT_TRANSFER: {
                const request = decode_abort_object_transfer_request(payload);
                if (request === null) {
                    preamble_only(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD));
                    return;
                }
                if (request.transaction_id.length !== TRANSACTION_ID_BYTES) {
                    preamble_only(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.INVALID_IDENTIFIER));
                    return;
                }
                const cleared = this.staging !== null && same(this.staging.transaction_id, request.transaction_id);
                if (cleared) {
                    this.staging = null;
                }
                answer(pb.AbortObjectTransferResponse, { status: OK, staging_cleared: cleared });
                return;
            }
            case MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER:
                this.#commit(payload, preamble_only, (active_sha256, reboot_required, already_active) => {
                    answer(pb.CommitObjectTransferResponse, {
                        status: OK,
                        object_type: OBJECT_TYPE.DISPLAY_BUNDLE as pb.CommitObjectTransferResponse["object_type"],
                        active_sha256,
                        reboot_required,
                        already_active
                    });
                    if (reboot_required) {
                        // The Gauge restarts once its answer is queued.
                        queueMicrotask(() => {
                            queueMicrotask(() => {
                                this.restart();
                            });
                        });
                    }
                });
                return;
            default:
                return;
        }
    }

    #begin(
        payload: Uint8Array,
        reply: (status: ResponseStatus, extra: { transaction_id: Uint8Array; next_offset: number; resumed: boolean } | null) => void
    ): void {
        const request = decode_begin_object_transfer_request(payload);
        if (request === null) {
            reply(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD), null);
            return;
        }
        const manifest = request.manifest;
        if (request.transaction_id.length !== 16 || manifest === null || manifest.sha256.length !== 32 ||
            !same(manifest.object_id, manifest.sha256) || manifest.target_device_id.length !== 16) {
            reply(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.INVALID_IDENTIFIER), null);
            return;
        }
        if (!this.#provisioned()) {
            reply(refusal(STATUS_CODE.WRONG_STATE, DETAIL_CODE.NOT_PROVISIONED), null);
            return;
        }
        if (manifest.object_type !== OBJECT_TYPE.DISPLAY_BUNDLE) {
            reply(refusal(STATUS_CODE.UNSUPPORTED, DETAIL_CODE.OBJECT_TYPE_UNSUPPORTED), null);
            return;
        }
        if (!this.supported_formats.includes(manifest.format_version)) {
            reply(refusal(STATUS_CODE.UNSUPPORTED, DETAIL_CODE.UNSUPPORTED_BUNDLE_FORMAT), null);
            return;
        }
        if (!same(manifest.target_device_id, this.device.device_id) || manifest.target_hw !== this.device.options.hardware) {
            reply(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.WRONG_TARGET), null);
            return;
        }
        if (this.panel === 0) {
            reply(refusal(STATUS_CODE.WRONG_STATE, DETAIL_CODE.DISPLAY_UNAVAILABLE), null);
            return;
        }
        if (manifest.encoded_size === 0) {
            // D-090: a manifest declaring no bytes is malformed, not too large.
            reply(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD), null);
            return;
        }
        if (manifest.encoded_size > this.max_encoded_bytes) {
            reply(refusal(STATUS_CODE.OUT_OF_SPACE, DETAIL_CODE.BUNDLE_TOO_LARGE), null);
            return;
        }
        if (manifest.decoded_size_limit !== manifest.encoded_size) {
            reply(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.DECLARED_SIZE_MISMATCH), null);
            return;
        }
        const staging = this.staging;
        if (staging !== null) {
            if (same(staging.transaction_id, request.transaction_id) && same_manifest(staging.manifest, manifest)) {
                reply(OK, { transaction_id: request.transaction_id, next_offset: staging.staged.length, resumed: true });
                return;
            }
            reply(refusal(STATUS_CODE.BUSY, DETAIL_CODE.TRANSACTION_BUSY), null);
            return;
        }
        this.staging = {
            transaction_id: request.transaction_id,
            manifest,
            sha256: manifest.sha256,
            size: manifest.encoded_size,
            format_version: manifest.format_version,
            staged: new Uint8Array(0),
            last_chunk: null
        };
        reply(OK, { transaction_id: request.transaction_id, next_offset: 0, resumed: false });
    }

    #chunk(
        payload: Uint8Array,
        refuse: (status: ResponseStatus) => void,
        reply: (next_offset: number, duplicate_accepted: boolean) => void
    ): void {
        const request = decode_write_object_chunk_request(payload);
        if (request === null) {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD));
            return;
        }
        this.chunk_sizes.push(request.data.length);
        const staging = this.staging;
        if (staging === null) {
            refuse(refusal(STATUS_CODE.NOT_FOUND, DETAIL_CODE.NO_TRANSACTION));
            return;
        }
        if (request.transaction_id.length !== TRANSACTION_ID_BYTES) {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.INVALID_IDENTIFIER));
            return;
        }
        if (!same(staging.transaction_id, request.transaction_id)) {
            refuse(refusal(STATUS_CODE.NOT_FOUND, DETAIL_CODE.TRANSACTION_MISMATCH));
            return;
        }
        if (request.data.length === 0 || request.data.length > this.max_chunk_bytes) {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD));
            return;
        }
        let duplicate = false;
        if (request.offset === staging.staged.length) {
            // As the firmware: at the next offset, the chunk's end must not pass the declared size.
            if (request.offset + request.data.length > staging.size) {
                refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.DECLARED_SIZE_MISMATCH));
                return;
            }
            const combined = new Uint8Array(staging.staged.length + request.data.length);
            combined.set(staging.staged);
            combined.set(request.data, staging.staged.length);
            staging.staged = combined;
            staging.last_chunk = { offset: request.offset, data: Uint8Array.from(request.data) };
        } else if (staging.last_chunk !== null && request.offset === staging.last_chunk.offset) {
            if (!same(staging.last_chunk.data, request.data)) {
                refuse(refusal(STATUS_CODE.INTEGRITY_FAILED, DETAIL_CODE.OVERLAP_CONFLICT));
                return;
            }
            duplicate = true;
        } else {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.NON_CONTIGUOUS_CHUNK));
            return;
        }
        this.#chunks_accepted += 1;
        if (this.stall_after_chunks !== null && this.#chunks_accepted > this.stall_after_chunks) {
            this.on_stall?.();
            return;
        }
        if (this.pull_cable_after_chunks !== null && this.#chunks_accepted === this.pull_cable_after_chunks) {
            this.pull_cable_after_chunks = null;
            this.pull_cable();
            if (this.replug_after_ms !== null) {
                setTimeout(() => {
                    this.plug();
                }, this.replug_after_ms);
            }
            return;
        }
        reply(staging.staged.length, duplicate);
    }

    #commit(
        payload: Uint8Array,
        refuse: (status: ResponseStatus) => void,
        reply: (active_sha256: Uint8Array, reboot_required: boolean, already_active: boolean) => void
    ): void {
        const request = decode_commit_object_transfer_request(payload);
        if (request === null) {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD));
            return;
        }
        if (request.transaction_id.length !== TRANSACTION_ID_BYTES) {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.INVALID_IDENTIFIER));
            return;
        }
        const staging = this.staging;
        const active = this.active;
        if (staging === null) {
            if (active !== null && same(active.sha256, request.sha256) && active.bytes.length === request.encoded_size) {
                reply(active.sha256, false, true);
                return;
            }
            refuse(refusal(STATUS_CODE.NOT_FOUND, DETAIL_CODE.NO_TRANSACTION));
            return;
        }
        if (!same(staging.transaction_id, request.transaction_id)) {
            refuse(refusal(STATUS_CODE.NOT_FOUND, DETAIL_CODE.TRANSACTION_MISMATCH));
            return;
        }
        // D-090: another size than the manifest's is checked before completeness, since
        // INCOMPLETE_BUNDLE would send the Console to resume a transfer that may be complete.
        if (request.encoded_size !== staging.size) {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.DECLARED_SIZE_MISMATCH));
            return;
        }
        if (staging.staged.length !== staging.size) {
            refuse(refusal(STATUS_CODE.WRONG_STATE, DETAIL_CODE.INCOMPLETE_BUNDLE));
            return;
        }
        if (!same(request.sha256, staging.sha256)) {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.DIGEST_MISMATCH));
            return;
        }
        if (this.fail_next_staging_read) {
            this.fail_next_staging_read = false;
            refuse(refusal(STATUS_CODE.INTERNAL_ERROR, DETAIL_CODE.NONE, "STAGING_READ_FAILED"));
            return;
        }
        const knob = this.refuse_next_commit;
        if (knob !== null) {
            this.refuse_next_commit = null;
            if (!knob.keep_staging) {
                this.staging = null;
            }
            refuse(knob.status);
            return;
        }
        // From here on the staged bytes are examined, and every refusal drops staging (D-085).
        this.staging = null;
        if (!same(sha256(staging.staged), staging.sha256)) {
            refuse(refusal(STATUS_CODE.INTEGRITY_FAILED, DETAIL_CODE.DIGEST_MISMATCH, "STAGED_BYTES_MISMATCH"));
            return;
        }
        if (active !== null && same(active.sha256, staging.sha256)) {
            reply(active.sha256, false, true);
            return;
        }
        let bundle: DisplayBundleV2;
        try {
            bundle = DisplayBundleV2.decode(staging.staged);
        } catch {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.MALFORMED_PAYLOAD, "DECODE_FAILED"));
            return;
        }
        if (bundle.format_version !== staging.format_version) {
            refuse(refusal(STATUS_CODE.UNSUPPORTED, DETAIL_CODE.UNSUPPORTED_BUNDLE_FORMAT, "FORMAT_UNSUPPORTED"));
            return;
        }
        if (!same(bundle.target_device_id, this.device.device_id)) {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.WRONG_TARGET, "DEVICE_MISMATCH"));
            return;
        }
        if (bundle.target_hardware !== this.device.options.hardware) {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.WRONG_TARGET, "HARDWARE_MISMATCH"));
            return;
        }
        if (Number(bundle.display_profile) !== this.panel) {
            refuse(refusal(STATUS_CODE.INVALID_ARGUMENT, DETAIL_CODE.WRONG_TARGET, "DISPLAY_PROFILE_MISMATCH"));
            return;
        }
        if (!same(bundle.dictionary_sha256, this.#dictionary_sha256())) {
            refuse(refusal(STATUS_CODE.WRONG_STATE, DETAIL_CODE.DICTIONARY_MISMATCH));
            return;
        }
        if (this.fail_next_store) {
            this.fail_next_store = false;
            refuse(refusal(STATUS_CODE.INTERNAL_ERROR, DETAIL_CODE.CONFIGURATION_STORE_FAILED, "slot write failed"));
            return;
        }
        // Persist to the slot not in use; it becomes the newest, so the restart selects it.
        const target: 0 | 1 = this.active_slot === null ? (this.slots[0] === null ? 0 : this.#newest() === 0 ? 1 : 0) : this.active_slot === 0 ? 1 : 0;
        this.#sequence += 1;
        this.slots[target] = {
            bytes: staging.staged,
            sha256: staging.sha256,
            format_version: staging.format_version,
            sequence: this.#sequence,
            refused_detail: null
        };
        this.commits += 1;
        reply(staging.sha256, true, false);
    }
}

/** A Gauge behind a link on which it falls silent once a CommitObjectTransfer request is written:
 * the commit reaches it and is acted on, and nothing it sends from then on, on this connection or
 * any later one, reaches the Console. The commit's answer is lost. With `pull_cable`, the cable is
 * also pulled for good right after the commit, so the port cannot even be opened again. */
export class SilentAfterCommitLink implements DeviceLink {
    readonly #gauge: SimulatedGauge;
    readonly #pull_cable: boolean;
    #handlers: LinkHandlers = { data: () => undefined, lost: () => undefined };
    #outbound = new RecordReader();
    commit_sent = false;

    constructor(gauge: SimulatedGauge, pull_cable: boolean) {
        this.#gauge = gauge;
        this.#pull_cable = pull_cable;
        gauge.set_handlers({
            data: (chunk) => {
                if (!this.commit_sent) {
                    this.#handlers.data(chunk);
                }
            },
            lost: () => this.#handlers.lost()
        });
    }

    set_handlers(handlers: LinkHandlers): void {
        this.#handlers = handlers;
    }

    async open(): Promise<void> {
        this.#outbound = new RecordReader();
        await this.#gauge.open();
    }

    async write(bytes: Uint8Array): Promise<void> {
        let commit = false;
        for (const outcome of this.#outbound.push_chunk(bytes)) {
            const header = outcome.validation.header;
            if (outcome.status === "record" && header !== null && header.message_type === MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER &&
                (header.flags & FLAG_REQUEST) !== 0) {
                commit = true;
                this.commit_sent = true;
            }
        }
        await this.#gauge.write(bytes);
        if (commit && this.#pull_cable) {
            this.#gauge.replug_after_ms = null;
            this.#gauge.pull_cable();
        }
    }

    async close(): Promise<void> {
        await this.#gauge.close();
    }
}
