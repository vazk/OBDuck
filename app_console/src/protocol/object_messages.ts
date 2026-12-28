// The typed object transfer, 0x0060 to 0x0065, and IdentifyGauge, 0x0023 (D-094).
//
// Adapters in the shape of `messages.ts`, kept in their own file: the generated code does the
// bytes, every decoder walks the payload through `wire_guard.accepts()` before decoding it, a
// submessage the sender omitted is `null`, and every enum comes back as the value on the wire.
// docs/17-mvp-usb-protocol.md § "Object transfer and layout install" is normative.
//
// The Console sends the requests and reads the responses, so those are what this file has, plus
// the request decoders a played device in a test needs to check what the Console sent.
//
// The request encoders refuse, by throwing, what this Console must never put on the wire, rather
// than leave a device to refuse it: an identifier that is not its exact length, a chunk that is
// empty or over the cap, a manifest that is missing, and an integer outside its field. A caller
// that hits one has a defect, not a bad input.

import type * as ctl from "./generated/control";
import * as pb from "./generated/usb";
import { status_or_default, wire_uint32 } from "./messages";
import type { ResponseStatus } from "./messages";
import { BOUNDS, MAX_IDENTIFY_DURATION_MS } from "./usb_constants";
import { accepts } from "./wire_guard";

// --- shapes ------------------------------------------------------------------

/** `obduck.ctl.ObjectManifest`, the manifest USB and the radio share (docs/14). */
export interface ObjectManifest {
    object_id: Uint8Array;
    object_type: number;
    target_device_id: Uint8Array;
    target_hw: string;
    format_version: number;
    encoded_size: number;
    decoded_size_limit: number;
    sha256: Uint8Array;
}

export interface BeginObjectTransferRequest {
    transaction_id: Uint8Array;
    manifest: ObjectManifest | null;
}

export interface BeginObjectTransferResponse {
    status: ResponseStatus;
    transaction_id: Uint8Array;
    next_offset: number;
    /** At most 1024, and binding on the Console when it is less. */
    max_chunk_bytes: number;
    resumed: boolean;
}

export interface WriteObjectChunkRequest {
    transaction_id: Uint8Array;
    offset: number;
    data: Uint8Array;
}

export interface WriteObjectChunkResponse {
    status: ResponseStatus;
    next_offset: number;
    duplicate_accepted: boolean;
}

export interface GetObjectTransferStatusResponse {
    status: ResponseStatus;
    transaction_active: boolean;
    transaction_id: Uint8Array;
    object_type: number;
    manifest_sha256: Uint8Array;
    next_offset: number;
    declared_size: number;
}

export interface CommitObjectTransferRequest {
    transaction_id: Uint8Array;
    sha256: Uint8Array;
    encoded_size: number;
}

export interface CommitObjectTransferResponse {
    status: ResponseStatus;
    object_type: number;
    active_sha256: Uint8Array;
    reboot_required: boolean;
    already_active: boolean;
}

export interface AbortObjectTransferRequest {
    transaction_id: Uint8Array;
}

export interface AbortObjectTransferResponse {
    status: ResponseStatus;
    staging_cleared: boolean;
}

export interface StoredObject {
    sha256: Uint8Array;
    encoded_size: number;
    format_version: number;
}

/** The GaugeStyle, ValueFont and DisplayUnit values a Gauge's image draws (D-100). */
export interface DisplaySupport {
    gauge_styles: number[];
    value_fonts: number[];
    /** Includes 0, a lamp channel's unit. */
    display_units: number[];
}

export interface DisplayObjectStatus {
    /** 0 when the panel is not running. */
    display_profile: number;
    dictionary_current: boolean;
    built_in_layout: boolean;
    /** null from an image that does not say what it draws. */
    supported: DisplaySupport | null;
}

export interface GetObjectStatusRequest {
    object_type: number;
}

export interface GetObjectStatusResponse {
    status: ResponseStatus;
    object_type: number;
    supported_formats: number[];
    max_encoded_bytes: number;
    active: StoredObject | null;
    previous: StoredObject | null;
    boot_outcome: number;
    boot_detail: string;
    display: DisplayObjectStatus | null;
    pending_transaction_id: Uint8Array;
}

export interface IdentifyGaugeRequest {
    /** 0 ends identification; otherwise 1 to 30000, which the Gauge clamps to. */
    duration_ms: number;
}

export interface IdentifyGaugeResponse {
    status: ResponseStatus;
    duration_ms: number;
}

// --- domain checks on the way out --------------------------------------------

const MAX_UINT32 = 0xffffffff;

const require_uint32 = (value: number, field: string): number => {
    if (!Number.isInteger(value) || value < 0 || value > MAX_UINT32) {
        throw new RangeError(`${field} must be a uint32, received ${String(value)}`);
    }
    return value;
};

const require_uint64 = (value: number, field: string): number => {
    if (!Number.isSafeInteger(value) || value < 0) {
        throw new RangeError(`${field} must be a non-negative safe integer, received ${String(value)}`);
    }
    return value;
};

const require_length = (value: Uint8Array, length: number, field: string): Uint8Array => {
    if (value.length !== length) {
        throw new RangeError(`${field} must be ${String(length)} bytes, received ${String(value.length)}`);
    }
    return value;
};

const require_at_most = (value: Uint8Array | string, bound: number, field: string): void => {
    const length = typeof value === "string" ? new TextEncoder().encode(value).length : value.length;
    if (length > bound) {
        throw new RangeError(`${field} may be at most ${String(bound)} bytes, received ${String(length)}`);
    }
};

// --- the generic halves, as in messages.ts ------------------------------------

interface Codec<T> {
    encode(message: T): { finish(): Uint8Array };
    decode(input: Uint8Array, length?: number): T;
}

const write = <T>(codec: Codec<T>, message: T): Uint8Array => codec.encode(message).finish();

const read = <T, U>(codec: Codec<T>, name: string, data: Uint8Array, convert: (message: T) => U): U | null => {
    if (!accepts(data, name)) {
        return null;
    }
    try {
        return convert(codec.decode(data));
    } catch {
        // Anything the generated decoder still throws on, such as a uint64 beyond 2^53, is
        // malformed input and a null return.
        return null;
    }
};

const from_optional = <T, U>(value: T | undefined, convert: (value: T) => U): U | null =>
    value === undefined ? null : convert(value);

// --- ObjectManifest ----------------------------------------------------------

const manifest_to_pb = (message: ObjectManifest): ctl.ObjectManifest => {
    require_at_most(message.object_id, BOUNDS.OBJECT_ID, "ObjectManifest.object_id");
    require_length(message.target_device_id, BOUNDS.DEVICE_ID, "ObjectManifest.target_device_id");
    require_at_most(message.target_hw, BOUNDS.HARDWARE_STRING, "ObjectManifest.target_hw");
    require_length(message.sha256, BOUNDS.SHA256, "ObjectManifest.sha256");
    return {
        object_id: message.object_id,
        object_type: require_uint32(message.object_type, "ObjectManifest.object_type") as ctl.ObjectType,
        target_device_id: message.target_device_id,
        target_hw: message.target_hw,
        format_version: require_uint32(message.format_version, "ObjectManifest.format_version"),
        encoded_size: require_uint64(message.encoded_size, "ObjectManifest.encoded_size"),
        decoded_size_limit: require_uint64(message.decoded_size_limit, "ObjectManifest.decoded_size_limit"),
        sha256: message.sha256
    };
};

const manifest_from_pb = (message: ctl.ObjectManifest): ObjectManifest => ({
    object_id: message.object_id,
    object_type: wire_uint32(message.object_type),
    target_device_id: message.target_device_id,
    target_hw: message.target_hw,
    format_version: message.format_version,
    encoded_size: message.encoded_size,
    decoded_size_limit: message.decoded_size_limit,
    sha256: message.sha256
});

const stored_from_pb = (message: pb.StoredObject): StoredObject => ({
    sha256: message.sha256,
    encoded_size: message.encoded_size,
    format_version: message.format_version
});

const support_from_pb = (message: pb.DisplaySupport): DisplaySupport => ({
    gauge_styles: message.gauge_styles.map(wire_uint32),
    value_fonts: message.value_fonts.map(wire_uint32),
    display_units: message.display_units.map(wire_uint32)
});

const display_from_pb = (message: pb.DisplayObjectStatus): DisplayObjectStatus => ({
    display_profile: wire_uint32(message.display_profile),
    dictionary_current: message.dictionary_current,
    built_in_layout: message.built_in_layout,
    supported: from_optional(message.supported, support_from_pb)
});

// --- 0x0060 BeginObjectTransfer ----------------------------------------------

export const encode_begin_object_transfer_request = (message: BeginObjectTransferRequest): Uint8Array => {
    if (message.manifest === null) {
        throw new RangeError("BeginObjectTransferRequest.manifest is required");
    }
    return write(pb.BeginObjectTransferRequest, {
        transaction_id: require_length(message.transaction_id, BOUNDS.TRANSACTION_ID, "BeginObjectTransferRequest.transaction_id"),
        manifest: manifest_to_pb(message.manifest)
    });
};

export const decode_begin_object_transfer_request = (data: Uint8Array): BeginObjectTransferRequest | null =>
    read(pb.BeginObjectTransferRequest, "obduck.usb.BeginObjectTransferRequest", data, (message) => ({
        transaction_id: message.transaction_id,
        manifest: from_optional(message.manifest, manifest_from_pb)
    }));

export const decode_begin_object_transfer_response = (data: Uint8Array): BeginObjectTransferResponse | null =>
    read(pb.BeginObjectTransferResponse, "obduck.usb.BeginObjectTransferResponse", data, (message) => ({
        status: status_or_default(message.status),
        transaction_id: message.transaction_id,
        next_offset: message.next_offset,
        max_chunk_bytes: message.max_chunk_bytes,
        resumed: message.resumed
    }));

// --- 0x0061 WriteObjectChunk -------------------------------------------------

export const encode_write_object_chunk_request = (message: WriteObjectChunkRequest): Uint8Array => {
    if (message.data.length === 0 || message.data.length > BOUNDS.OBJECT_CHUNK_DATA) {
        throw new RangeError(
            `WriteObjectChunkRequest.data must be 1 to ${String(BOUNDS.OBJECT_CHUNK_DATA)} bytes, received ${String(message.data.length)}`
        );
    }
    return write(pb.WriteObjectChunkRequest, {
        transaction_id: require_length(message.transaction_id, BOUNDS.TRANSACTION_ID, "WriteObjectChunkRequest.transaction_id"),
        offset: require_uint32(message.offset, "WriteObjectChunkRequest.offset"),
        data: message.data
    });
};

export const decode_write_object_chunk_request = (data: Uint8Array): WriteObjectChunkRequest | null =>
    read(pb.WriteObjectChunkRequest, "obduck.usb.WriteObjectChunkRequest", data, (message) => ({
        transaction_id: message.transaction_id,
        offset: message.offset,
        data: message.data
    }));

export const decode_write_object_chunk_response = (data: Uint8Array): WriteObjectChunkResponse | null =>
    read(pb.WriteObjectChunkResponse, "obduck.usb.WriteObjectChunkResponse", data, (message) => ({
        status: status_or_default(message.status),
        next_offset: message.next_offset,
        duplicate_accepted: message.duplicate_accepted
    }));

// --- 0x0062 GetObjectTransferStatus ------------------------------------------

/** The request carries no fields; an empty payload is its encoding. */
export const encode_get_object_transfer_status_request = (): Uint8Array => new Uint8Array(0);

export const decode_get_object_transfer_status_request = (data: Uint8Array): boolean =>
    read(pb.GetObjectTransferStatusRequest, "obduck.usb.GetObjectTransferStatusRequest", data, () => true) ?? false;

export const decode_get_object_transfer_status_response = (data: Uint8Array): GetObjectTransferStatusResponse | null =>
    read(pb.GetObjectTransferStatusResponse, "obduck.usb.GetObjectTransferStatusResponse", data, (message) => ({
        status: status_or_default(message.status),
        transaction_active: message.transaction_active,
        transaction_id: message.transaction_id,
        object_type: wire_uint32(message.object_type),
        manifest_sha256: message.manifest_sha256,
        next_offset: message.next_offset,
        declared_size: message.declared_size
    }));

// --- 0x0063 CommitObjectTransfer ---------------------------------------------

export const encode_commit_object_transfer_request = (message: CommitObjectTransferRequest): Uint8Array =>
    write(pb.CommitObjectTransferRequest, {
        transaction_id: require_length(message.transaction_id, BOUNDS.TRANSACTION_ID, "CommitObjectTransferRequest.transaction_id"),
        sha256: require_length(message.sha256, BOUNDS.SHA256, "CommitObjectTransferRequest.sha256"),
        encoded_size: require_uint64(message.encoded_size, "CommitObjectTransferRequest.encoded_size")
    });

export const decode_commit_object_transfer_request = (data: Uint8Array): CommitObjectTransferRequest | null =>
    read(pb.CommitObjectTransferRequest, "obduck.usb.CommitObjectTransferRequest", data, (message) => ({
        transaction_id: message.transaction_id,
        sha256: message.sha256,
        encoded_size: message.encoded_size
    }));

export const decode_commit_object_transfer_response = (data: Uint8Array): CommitObjectTransferResponse | null =>
    read(pb.CommitObjectTransferResponse, "obduck.usb.CommitObjectTransferResponse", data, (message) => ({
        status: status_or_default(message.status),
        object_type: wire_uint32(message.object_type),
        active_sha256: message.active_sha256,
        reboot_required: message.reboot_required,
        already_active: message.already_active
    }));

// --- 0x0064 AbortObjectTransfer ----------------------------------------------

export const encode_abort_object_transfer_request = (message: AbortObjectTransferRequest): Uint8Array =>
    write(pb.AbortObjectTransferRequest, {
        transaction_id: require_length(message.transaction_id, BOUNDS.TRANSACTION_ID, "AbortObjectTransferRequest.transaction_id")
    });

export const decode_abort_object_transfer_request = (data: Uint8Array): AbortObjectTransferRequest | null =>
    read(pb.AbortObjectTransferRequest, "obduck.usb.AbortObjectTransferRequest", data, (message) => ({
        transaction_id: message.transaction_id
    }));

export const decode_abort_object_transfer_response = (data: Uint8Array): AbortObjectTransferResponse | null =>
    read(pb.AbortObjectTransferResponse, "obduck.usb.AbortObjectTransferResponse", data, (message) => ({
        status: status_or_default(message.status),
        staging_cleared: message.staging_cleared
    }));

// --- 0x0065 GetObjectStatus --------------------------------------------------

export const encode_get_object_status_request = (message: GetObjectStatusRequest): Uint8Array =>
    write(pb.GetObjectStatusRequest, {
        object_type: require_uint32(message.object_type, "GetObjectStatusRequest.object_type") as ctl.ObjectType
    });

export const decode_get_object_status_request = (data: Uint8Array): GetObjectStatusRequest | null =>
    read(pb.GetObjectStatusRequest, "obduck.usb.GetObjectStatusRequest", data, (message) => ({
        object_type: wire_uint32(message.object_type)
    }));

export const decode_get_object_status_response = (data: Uint8Array): GetObjectStatusResponse | null =>
    read(pb.GetObjectStatusResponse, "obduck.usb.GetObjectStatusResponse", data, (message) => ({
        status: status_or_default(message.status),
        object_type: wire_uint32(message.object_type),
        supported_formats: [...message.supported_formats],
        max_encoded_bytes: message.max_encoded_bytes,
        active: from_optional(message.active, stored_from_pb),
        previous: from_optional(message.previous, stored_from_pb),
        boot_outcome: wire_uint32(message.boot_outcome),
        boot_detail: message.boot_detail,
        display: from_optional(message.display, display_from_pb),
        pending_transaction_id: message.pending_transaction_id
    }));

// --- 0x0023 IdentifyGauge ----------------------------------------------------

/** The Gauge clamps a duration above 30 s; this does not, so a played corpus can send one. The
 * install session clamps before it asks. */
export const encode_identify_gauge_request = (message: IdentifyGaugeRequest): Uint8Array =>
    write(pb.IdentifyGaugeRequest, { duration_ms: require_uint32(message.duration_ms, "IdentifyGaugeRequest.duration_ms") });

export const decode_identify_gauge_request = (data: Uint8Array): IdentifyGaugeRequest | null =>
    read(pb.IdentifyGaugeRequest, "obduck.usb.IdentifyGaugeRequest", data, (message) => ({ duration_ms: message.duration_ms }));

export const decode_identify_gauge_response = (data: Uint8Array): IdentifyGaugeResponse | null =>
    read(pb.IdentifyGaugeResponse, "obduck.usb.IdentifyGaugeResponse", data, (message) => ({
        status: status_or_default(message.status),
        duration_ms: message.duration_ms
    }));

/** A duration the Gauge will show as asked: 0 ends identification, anything longer than 30 s is
 * 30 s. */
export const clamp_identify_duration = (duration_ms: number): number =>
    Math.min(Math.max(0, Math.floor(duration_ms)), MAX_IDENTIFY_DURATION_MS);
