// The G2 payload messages, as the Console sees them.
//
// These are adapters, not a codec. `generated/usb.ts` and `generated/control.ts` come from
// ts-proto and do the bytes; this file converts between them and the interfaces the rest of
// the Console uses, and applies the checks the generated code does not make (`wire_guard.ts`).
// The firmware's half of the same cutoff is nanopb behind the typed structs in
// `lib_firmware/components/usb_protocol/include/obduck/usb_protocol/messages.hpp`.
//
// Why an adapter layer at all, rather than using the generated types directly:
//
//   - A submessage the sender omitted is `undefined` in generated code and `null` here.
//     `null` is a decision the sender made; `undefined` is indistinguishable from a field
//     nobody thought about, and this protocol has several fields whose absence is meaningful.
//   - The generated names would otherwise spread `StatusReport | undefined` and ts-proto's
//     own enums through every caller, so regenerating with different options would be a
//     change to the whole application instead of to this file.
//   - Encoding needs domain checks the generated writer does not make. `BinaryWriter.uint32`
//     wraps a negative number silently, which would put a value on the wire that the
//     firmware refuses and no Console test would notice.
//   - Decoding needs one correction the generated reader does not make: it reads an enum as
//     `int32`, so a status code at or above 2^31 that the guard accepted would come back
//     negative. `wire_uint32()` gives back the value on the wire.
//
// Every decoder walks the payload through `wire_guard.accepts()` before decoding it. That is
// where wire-type strictness, the schema's bounds and varint sanity are enforced; without it
// the Console would accept messages the firmware rejects.
//
// The exported names are the protocol's, not ts-proto's: `usb_client.ts`, `telemetry_sink.ts`
// and the vector tests are written against them and do not import the generated modules.

import type * as ctl from "./generated/control";
import * as pb from "./generated/usb";
import { accepts } from "./wire_guard";
import { BOUNDS, STATUS_CODE } from "./usb_constants";

// --- shapes ------------------------------------------------------------------
//
// These stay hand-written. They are the protocol's vocabulary, and a generated interface
// that changes shape when a generator option changes is not a vocabulary.

export interface ResponseStatus {
    status: number;
    detail_code: number;
    human_detail: string;
}

export interface ProtocolRange {
    min_major: number;
    max_major: number;
    max_minor: number;
}

export interface SizeLimits {
    max_record_payload: number;
    max_provision_chunk: number;
    max_bundle_bytes: number;
    max_pipelined_requests: number;
    max_telemetry_signals: number;
}

export interface HelloRequest {
    console_protocol_major: number;
    console_protocol_minor: number;
    console_version: string;
}

export interface HelloResponse {
    status: ResponseStatus;
    device_kind: number;
    hardware_revision: string;
    firmware_version: string;
    supported: ProtocolRange | null;
    provisioning_state: number;
    factory_wifi_mac: Uint8Array;
    device_id: Uint8Array;
    project_id: Uint8Array;
    project_revision: number;
    limits: SizeLimits | null;
    pending_transaction_id: Uint8Array;
}

/** `obduck.ctl.StatusReport`, carried inside `GetStatusResponse`. Its field numbers come
 * from `schema/control.proto` and must not be changed independently of that file. */
export interface StatusReport {
    project_id: Uint8Array;
    hub_device_id: Uint8Array;
    project_revision: number;
    state_revision: number;
    boot_nonce: Uint8Array;
    can_mode: number;
    streaming: boolean;
    logging: boolean;
    storage_fault: boolean;
    configuration_fault: boolean;
    dictionary_sha256: Uint8Array;
    last_error: number;
    fw_version: string;
    uptime_us: number;
}

export interface GetStatusResponse {
    status: ResponseStatus;
    report: StatusReport | null;
    telemetry_subscription_active: boolean;
    log_read_session_active: boolean;
    provisioning_state: number;
    pending_transaction_id: Uint8Array;
}

export interface BundleManifest {
    bundle_format_version: number;
    target_device_id: Uint8Array;
    target_hardware: string;
    project_id: Uint8Array;
    project_revision: number;
    encoded_size: number;
    decoded_size_limit: number;
    sha256: Uint8Array;
}

export interface BeginProvisionRequest {
    transaction_id: Uint8Array;
    manifest: BundleManifest | null;
    replace_pending: boolean;
}

export interface BeginProvisionResponse {
    status: ResponseStatus;
    transaction_id: Uint8Array;
    next_offset: number;
    max_chunk_bytes: number;
    resumed: boolean;
}

export interface WriteProvisionChunkRequest {
    transaction_id: Uint8Array;
    offset: number;
    data: Uint8Array;
}

export interface WriteProvisionChunkResponse {
    status: ResponseStatus;
    next_offset: number;
    duplicate_accepted: boolean;
}

export interface GetProvisionStatusRequest {
    transaction_id: Uint8Array;
}

export interface GetProvisionStatusResponse {
    status: ResponseStatus;
    transaction_active: boolean;
    transaction_id: Uint8Array;
    manifest_sha256: Uint8Array;
    next_offset: number;
    declared_size: number;
}

export interface CommitProvisionRequest {
    transaction_id: Uint8Array;
    sha256: Uint8Array;
    encoded_size: number;
}

export interface CommitProvisionResponse {
    status: ResponseStatus;
    activated_project_revision: number;
    reboot_required: boolean;
    already_active: boolean;
}

export interface AbortProvisionRequest {
    transaction_id: Uint8Array;
}

export interface AbortProvisionResponse {
    status: ResponseStatus;
    staging_cleared: boolean;
}

export interface SubscribeTelemetryRequest {
    requested_hz: number;
    expected_dictionary_sha256: Uint8Array;
}

export interface SubscribeTelemetryResponse {
    status: ResponseStatus;
    granted_hz: number;
    dictionary_sha256: Uint8Array;
    max_signals_per_event: number;
}

export interface UnsubscribeTelemetryResponse {
    status: ResponseStatus;
    was_subscribed: boolean;
}

export interface TelemetrySignal {
    slot: number;
    value: number;
    acquisition_group: number;
    valid: boolean;
}

export interface AcquisitionAge {
    acquisition_group: number;
    age_ms: number;
    stale: boolean;
}

export interface TelemetryEvent {
    dictionary_sha256: Uint8Array;
    monotonic_us: number;
    signals: TelemetrySignal[];
    ages: AcquisitionAge[];
    dropped_since_last: number;
    sequence: number;
}

// --- defaults ----------------------------------------------------------------

export const empty_response_status = (): ResponseStatus => ({
    status: STATUS_CODE.OK,
    detail_code: 0,
    human_detail: ""
});

export const empty_hello_request = (): HelloRequest => ({
    console_protocol_major: 0,
    console_protocol_minor: 0,
    console_version: ""
});

export const empty_bundle_manifest = (): BundleManifest => ({
    bundle_format_version: 0,
    target_device_id: new Uint8Array(0),
    target_hardware: "",
    project_id: new Uint8Array(0),
    project_revision: 0,
    encoded_size: 0,
    decoded_size_limit: 0,
    sha256: new Uint8Array(0)
});

// --- domain checks on the way out --------------------------------------------
//
// `BinaryWriter.uint32(-1)` writes 0xffffffff and reports success. A wrapped value is a
// message the firmware refuses, produced by a Console that believed it had sent something
// else, so every integer is checked before it reaches the writer. These throw rather than
// return null: a caller encoding an out-of-domain value has a defect, not a bad input.

const MAX_UINT32 = 0xffffffff;

const require_uint32 = (value: number, field: string): number => {
    if (!Number.isInteger(value) || value < 0 || value > MAX_UINT32) {
        throw new RangeError(`${field} must be a uint32, received ${String(value)}`);
    }
    return value;
};

const require_uint64 = (value: number, field: string): number => {
    if (!Number.isInteger(value) || value < 0 || !Number.isSafeInteger(value)) {
        throw new RangeError(
            `${field} must be a non-negative safe integer, received ${String(value)}`
        );
    }
    return value;
};

const require_float = (value: number, field: string): number => {
    if (!Number.isFinite(value) && !Number.isNaN(value)) {
        throw new RangeError(`${field} must be a float, received ${String(value)}`);
    }
    return value;
};

// --- shape conversion --------------------------------------------------------
//
// `status_or_default`, `status_to_pb`, `report_from_pb`, `report_to_pb` and `wire_uint32` are
// exported for `commands.ts` alone: `ExecuteCommandResponse` carries the same preamble and the
// same `StatusReport`, and one conversion of each is what keeps the two from drifting.

/** A submessage the sender omitted. `undefined` in generated code, `null` in ours. */
const from_optional = <T, U>(value: T | undefined, convert: (value: T) => U): U | null => {
    return value === undefined ? null : convert(value);
};

/** The reverse. `undefined` is what the generated encoder reads as "do not emit". */
const to_optional = <T, U>(value: T | null, convert: (value: T) => U): U | undefined => {
    return value === null ? undefined : convert(value);
};

/** A message the sender omitted entirely still has to yield a preamble-shaped default. */
export const status_or_default = (value: pb.ResponseStatus | undefined): ResponseStatus => {
    return value === undefined ? empty_response_status() : status_from_pb(value);
};

/**
 * An enum field as it was on the wire. ts-proto reads every enum as `int32`, so a five-byte
 * varint at or above 2^31 comes back negative. The wire guard has already held every 32-bit
 * field to 32 bits, unsigned, and `>>> 0` gives back that value. Every enum a decoder hands
 * out goes through this; `commands.ts` uses it for `CommandResult.status`.
 */
export const wire_uint32 = (value: number): number => value >>> 0;

// --- ResponseStatus ----------------------------------------------------------

export const status_to_pb = (message: ResponseStatus): pb.ResponseStatus => ({
    status: require_uint32(message.status, "ResponseStatus.status") as ctl.StatusCode,
    detail_code: require_uint32(message.detail_code, "ResponseStatus.detail_code"),
    human_detail: message.human_detail
});

const status_from_pb = (message: pb.ResponseStatus): ResponseStatus => ({
    status: wire_uint32(message.status),
    detail_code: message.detail_code,
    human_detail: message.human_detail
});

const range_to_pb = (message: ProtocolRange): pb.ProtocolRange => ({
    min_major: require_uint32(message.min_major, "ProtocolRange.min_major"),
    max_major: require_uint32(message.max_major, "ProtocolRange.max_major"),
    max_minor: require_uint32(message.max_minor, "ProtocolRange.max_minor")
});

const range_from_pb = (message: pb.ProtocolRange): ProtocolRange => ({
    min_major: message.min_major,
    max_major: message.max_major,
    max_minor: message.max_minor
});

const limits_to_pb = (message: SizeLimits): pb.SizeLimits => ({
    max_record_payload: require_uint32(message.max_record_payload, "SizeLimits.max_record_payload"),
    max_provision_chunk: require_uint32(
        message.max_provision_chunk,
        "SizeLimits.max_provision_chunk"
    ),
    max_bundle_bytes: require_uint32(message.max_bundle_bytes, "SizeLimits.max_bundle_bytes"),
    max_pipelined_requests: require_uint32(
        message.max_pipelined_requests,
        "SizeLimits.max_pipelined_requests"
    ),
    max_telemetry_signals: require_uint32(
        message.max_telemetry_signals,
        "SizeLimits.max_telemetry_signals"
    )
});

const limits_from_pb = (message: pb.SizeLimits): SizeLimits => ({
    max_record_payload: message.max_record_payload,
    max_provision_chunk: message.max_provision_chunk,
    max_bundle_bytes: message.max_bundle_bytes,
    max_pipelined_requests: message.max_pipelined_requests,
    max_telemetry_signals: message.max_telemetry_signals
});

export const report_to_pb = (message: StatusReport): ctl.StatusReport => ({
    project_id: message.project_id,
    hub_device_id: message.hub_device_id,
    project_revision: require_uint32(message.project_revision, "StatusReport.project_revision"),
    state_revision: require_uint32(message.state_revision, "StatusReport.state_revision"),
    boot_nonce: message.boot_nonce,
    can_mode: require_uint32(message.can_mode, "StatusReport.can_mode") as ctl.CanMode,
    streaming: message.streaming,
    logging: message.logging,
    storage_fault: message.storage_fault,
    configuration_fault: message.configuration_fault,
    dictionary_sha256: message.dictionary_sha256,
    last_error: require_uint32(message.last_error, "StatusReport.last_error"),
    fw_version: message.fw_version,
    uptime_us: require_uint64(message.uptime_us, "StatusReport.uptime_us")
});

export const report_from_pb = (message: ctl.StatusReport): StatusReport => ({
    project_id: message.project_id,
    hub_device_id: message.hub_device_id,
    project_revision: message.project_revision,
    state_revision: message.state_revision,
    boot_nonce: message.boot_nonce,
    can_mode: wire_uint32(message.can_mode),
    streaming: message.streaming,
    logging: message.logging,
    storage_fault: message.storage_fault,
    configuration_fault: message.configuration_fault,
    dictionary_sha256: message.dictionary_sha256,
    last_error: message.last_error,
    fw_version: message.fw_version,
    uptime_us: message.uptime_us
});

const manifest_to_pb = (message: BundleManifest): pb.BundleManifest => ({
    bundle_format_version: require_uint32(
        message.bundle_format_version,
        "BundleManifest.bundle_format_version"
    ),
    target_device_id: message.target_device_id,
    target_hardware: message.target_hardware,
    project_id: message.project_id,
    project_revision: require_uint32(message.project_revision, "BundleManifest.project_revision"),
    encoded_size: require_uint32(message.encoded_size, "BundleManifest.encoded_size"),
    decoded_size_limit: require_uint32(
        message.decoded_size_limit,
        "BundleManifest.decoded_size_limit"
    ),
    sha256: message.sha256
});

const manifest_from_pb = (message: pb.BundleManifest): BundleManifest => ({
    bundle_format_version: message.bundle_format_version,
    target_device_id: message.target_device_id,
    target_hardware: message.target_hardware,
    project_id: message.project_id,
    project_revision: message.project_revision,
    encoded_size: message.encoded_size,
    decoded_size_limit: message.decoded_size_limit,
    sha256: message.sha256
});

// --- the generic halves ------------------------------------------------------
//
// Every encoder is "convert, then write" and every decoder is "check, decode, convert".
// Writing that out once means a new message cannot accidentally skip the guard.

interface Codec<T> {
    encode(message: T): { finish(): Uint8Array };
    decode(input: Uint8Array, length?: number): T;
}

const write = <T>(codec: Codec<T>, message: T): Uint8Array => {
    return codec.encode(message).finish();
};

const read = <T, U>(
    codec: Codec<T>,
    name: string,
    data: Uint8Array,
    convert: (message: T) => U
): U | null => {
    if (!accepts(data, name)) {
        return null;
    }
    try {
        return convert(codec.decode(data));
    } catch {
        // The guard has already refused everything it knows how to name. Anything the
        // generated decoder still throws on is malformed input, and malformed input is a
        // null return, never an exception reaching the renderer.
        return null;
    }
};

// --- the response preamble ---------------------------------------------------

/** A response payload carrying nothing but the preamble. Every response message has `status`
 * as field 1, so this is a valid encoding of any of them — which is what lets a refusal be
 * sent for a message type whose success payload the refuser never built. */
export const encode_status_only_payload = (status: ResponseStatus): Uint8Array => {
    return write(pb.ResponsePreamble, { status: status_to_pb(status) });
};

/** Reads field 1 of any response payload: the outcome of a response whose remaining fields
 * the Console does not understand. Null when the payload carries no preamble at all, which
 * is not a response this protocol defines. */
export const decode_response_preamble = (data: Uint8Array): ResponseStatus | null => {
    return read(pb.ResponsePreamble, "obduck.usb.ResponsePreamble", data, (message) =>
        message.status === undefined ? null : status_from_pb(message.status)
    );
};

// --- Hello -------------------------------------------------------------------

export const encode_hello_request = (message: HelloRequest): Uint8Array => {
    return write(pb.HelloRequest, {
        console_protocol_major: require_uint32(
            message.console_protocol_major,
            "HelloRequest.console_protocol_major"
        ),
        console_protocol_minor: require_uint32(
            message.console_protocol_minor,
            "HelloRequest.console_protocol_minor"
        ),
        console_version: message.console_version
    });
};

export const decode_hello_request = (data: Uint8Array): HelloRequest | null => {
    return read(pb.HelloRequest, "obduck.usb.HelloRequest", data, (message) => ({
        console_protocol_major: message.console_protocol_major,
        console_protocol_minor: message.console_protocol_minor,
        console_version: message.console_version
    }));
};

export const encode_hello_response = (message: HelloResponse): Uint8Array => {
    return write(pb.HelloResponse, {
        status: status_to_pb(message.status),
        device_kind: require_uint32(message.device_kind, "HelloResponse.device_kind") as ctl.DeviceRole,
        hardware_revision: message.hardware_revision,
        firmware_version: message.firmware_version,
        supported: to_optional(message.supported, range_to_pb),
        provisioning_state: require_uint32(
            message.provisioning_state,
            "HelloResponse.provisioning_state"
        ) as pb.ProvisioningState,
        factory_wifi_mac: message.factory_wifi_mac,
        device_id: message.device_id,
        project_id: message.project_id,
        project_revision: require_uint32(message.project_revision, "HelloResponse.project_revision"),
        limits: to_optional(message.limits, limits_to_pb),
        pending_transaction_id: message.pending_transaction_id
    });
};

export const decode_hello_response = (data: Uint8Array): HelloResponse | null => {
    return read(pb.HelloResponse, "obduck.usb.HelloResponse", data, (message) => ({
        status: status_or_default(message.status),
        device_kind: wire_uint32(message.device_kind),
        hardware_revision: message.hardware_revision,
        firmware_version: message.firmware_version,
        supported: from_optional(message.supported, range_from_pb),
        provisioning_state: wire_uint32(message.provisioning_state),
        factory_wifi_mac: message.factory_wifi_mac,
        device_id: message.device_id,
        project_id: message.project_id,
        project_revision: message.project_revision,
        limits: from_optional(message.limits, limits_from_pb),
        pending_transaction_id: message.pending_transaction_id
    }));
};

// --- GetStatus ---------------------------------------------------------------

/** The request carries no fields. It is still a message, and an empty payload is its
 * encoding — not an absence of one. */
export const encode_get_status_request = (): Uint8Array => new Uint8Array(0);

export const decode_get_status_request = (data: Uint8Array): boolean =>
    read(pb.GetStatusRequest, "obduck.usb.GetStatusRequest", data, () => true) ?? false;

export const encode_get_status_response = (message: GetStatusResponse): Uint8Array => {
    return write(pb.GetStatusResponse, {
        status: status_to_pb(message.status),
        report: to_optional(message.report, report_to_pb),
        telemetry_subscription_active: message.telemetry_subscription_active,
        log_read_session_active: message.log_read_session_active,
        provisioning_state: require_uint32(
            message.provisioning_state,
            "GetStatusResponse.provisioning_state"
        ) as pb.ProvisioningState,
        pending_transaction_id: message.pending_transaction_id
    });
};

export const decode_get_status_response = (data: Uint8Array): GetStatusResponse | null => {
    return read(pb.GetStatusResponse, "obduck.usb.GetStatusResponse", data, (message) => ({
        status: status_or_default(message.status),
        report: from_optional(message.report, report_from_pb),
        telemetry_subscription_active: message.telemetry_subscription_active,
        log_read_session_active: message.log_read_session_active,
        provisioning_state: wire_uint32(message.provisioning_state),
        pending_transaction_id: message.pending_transaction_id
    }));
};

// --- provisioning ------------------------------------------------------------

export const encode_begin_provision_request = (message: BeginProvisionRequest): Uint8Array => {
    return write(pb.BeginProvisionRequest, {
        transaction_id: message.transaction_id,
        manifest: to_optional(message.manifest, manifest_to_pb),
        replace_pending: message.replace_pending
    });
};

export const decode_begin_provision_request = (data: Uint8Array): BeginProvisionRequest | null => {
    return read(pb.BeginProvisionRequest, "obduck.usb.BeginProvisionRequest", data, (message) => ({
        transaction_id: message.transaction_id,
        manifest: from_optional(message.manifest, manifest_from_pb),
        replace_pending: message.replace_pending
    }));
};

export const encode_begin_provision_response = (message: BeginProvisionResponse): Uint8Array => {
    return write(pb.BeginProvisionResponse, {
        status: status_to_pb(message.status),
        transaction_id: message.transaction_id,
        next_offset: require_uint32(message.next_offset, "BeginProvisionResponse.next_offset"),
        max_chunk_bytes: require_uint32(
            message.max_chunk_bytes,
            "BeginProvisionResponse.max_chunk_bytes"
        ),
        resumed: message.resumed
    });
};

export const decode_begin_provision_response = (
    data: Uint8Array
): BeginProvisionResponse | null => {
    return read(pb.BeginProvisionResponse, "obduck.usb.BeginProvisionResponse", data, (message) => ({
        status: status_or_default(message.status),
        transaction_id: message.transaction_id,
        next_offset: message.next_offset,
        max_chunk_bytes: message.max_chunk_bytes,
        resumed: message.resumed
    }));
};

export const encode_write_provision_chunk_request = (
    message: WriteProvisionChunkRequest
): Uint8Array => {
    return write(pb.WriteProvisionChunkRequest, {
        transaction_id: message.transaction_id,
        offset: require_uint32(message.offset, "WriteProvisionChunkRequest.offset"),
        data: message.data
    });
};

export const decode_write_provision_chunk_request = (
    data: Uint8Array
): WriteProvisionChunkRequest | null => {
    return read(
        pb.WriteProvisionChunkRequest,
        "obduck.usb.WriteProvisionChunkRequest",
        data,
        (message) => ({
            transaction_id: message.transaction_id,
            offset: message.offset,
            data: message.data
        })
    );
};

export const encode_write_provision_chunk_response = (
    message: WriteProvisionChunkResponse
): Uint8Array => {
    return write(pb.WriteProvisionChunkResponse, {
        status: status_to_pb(message.status),
        next_offset: require_uint32(message.next_offset, "WriteProvisionChunkResponse.next_offset"),
        duplicate_accepted: message.duplicate_accepted
    });
};

export const decode_write_provision_chunk_response = (
    data: Uint8Array
): WriteProvisionChunkResponse | null => {
    return read(
        pb.WriteProvisionChunkResponse,
        "obduck.usb.WriteProvisionChunkResponse",
        data,
        (message) => ({
            status: status_or_default(message.status),
            next_offset: message.next_offset,
            duplicate_accepted: message.duplicate_accepted
        })
    );
};

export const encode_get_provision_status_request = (
    message: GetProvisionStatusRequest
): Uint8Array => {
    return write(pb.GetProvisionStatusRequest, { transaction_id: message.transaction_id });
};

export const decode_get_provision_status_request = (
    data: Uint8Array
): GetProvisionStatusRequest | null => {
    return read(
        pb.GetProvisionStatusRequest,
        "obduck.usb.GetProvisionStatusRequest",
        data,
        (message) => ({ transaction_id: message.transaction_id })
    );
};

export const encode_get_provision_status_response = (
    message: GetProvisionStatusResponse
): Uint8Array => {
    return write(pb.GetProvisionStatusResponse, {
        status: status_to_pb(message.status),
        transaction_active: message.transaction_active,
        transaction_id: message.transaction_id,
        manifest_sha256: message.manifest_sha256,
        next_offset: require_uint32(message.next_offset, "GetProvisionStatusResponse.next_offset"),
        declared_size: require_uint32(
            message.declared_size,
            "GetProvisionStatusResponse.declared_size"
        )
    });
};

export const decode_get_provision_status_response = (
    data: Uint8Array
): GetProvisionStatusResponse | null => {
    return read(
        pb.GetProvisionStatusResponse,
        "obduck.usb.GetProvisionStatusResponse",
        data,
        (message) => ({
            status: status_or_default(message.status),
            transaction_active: message.transaction_active,
            transaction_id: message.transaction_id,
            manifest_sha256: message.manifest_sha256,
            next_offset: message.next_offset,
            declared_size: message.declared_size
        })
    );
};

export const encode_commit_provision_request = (message: CommitProvisionRequest): Uint8Array => {
    return write(pb.CommitProvisionRequest, {
        transaction_id: message.transaction_id,
        sha256: message.sha256,
        encoded_size: require_uint32(message.encoded_size, "CommitProvisionRequest.encoded_size")
    });
};

export const decode_commit_provision_request = (
    data: Uint8Array
): CommitProvisionRequest | null => {
    return read(
        pb.CommitProvisionRequest,
        "obduck.usb.CommitProvisionRequest",
        data,
        (message) => ({
            transaction_id: message.transaction_id,
            sha256: message.sha256,
            encoded_size: message.encoded_size
        })
    );
};

export const encode_commit_provision_response = (message: CommitProvisionResponse): Uint8Array => {
    return write(pb.CommitProvisionResponse, {
        status: status_to_pb(message.status),
        activated_project_revision: require_uint32(
            message.activated_project_revision,
            "CommitProvisionResponse.activated_project_revision"
        ),
        reboot_required: message.reboot_required,
        already_active: message.already_active
    });
};

export const decode_commit_provision_response = (
    data: Uint8Array
): CommitProvisionResponse | null => {
    return read(
        pb.CommitProvisionResponse,
        "obduck.usb.CommitProvisionResponse",
        data,
        (message) => ({
            status: status_or_default(message.status),
            activated_project_revision: message.activated_project_revision,
            reboot_required: message.reboot_required,
            already_active: message.already_active
        })
    );
};

export const encode_abort_provision_request = (message: AbortProvisionRequest): Uint8Array => {
    return write(pb.AbortProvisionRequest, { transaction_id: message.transaction_id });
};

export const decode_abort_provision_request = (data: Uint8Array): AbortProvisionRequest | null => {
    return read(pb.AbortProvisionRequest, "obduck.usb.AbortProvisionRequest", data, (message) => ({
        transaction_id: message.transaction_id
    }));
};

export const encode_abort_provision_response = (message: AbortProvisionResponse): Uint8Array => {
    return write(pb.AbortProvisionResponse, {
        status: status_to_pb(message.status),
        staging_cleared: message.staging_cleared
    });
};

export const decode_abort_provision_response = (
    data: Uint8Array
): AbortProvisionResponse | null => {
    return read(
        pb.AbortProvisionResponse,
        "obduck.usb.AbortProvisionResponse",
        data,
        (message) => ({
            status: status_or_default(message.status),
            staging_cleared: message.staging_cleared
        })
    );
};

// --- telemetry ---------------------------------------------------------------

export const encode_subscribe_telemetry_request = (
    message: SubscribeTelemetryRequest
): Uint8Array => {
    return write(pb.SubscribeTelemetryRequest, {
        requested_hz: require_uint32(message.requested_hz, "SubscribeTelemetryRequest.requested_hz"),
        expected_dictionary_sha256: message.expected_dictionary_sha256
    });
};

export const decode_subscribe_telemetry_request = (
    data: Uint8Array
): SubscribeTelemetryRequest | null => {
    return read(
        pb.SubscribeTelemetryRequest,
        "obduck.usb.SubscribeTelemetryRequest",
        data,
        (message) => ({
            requested_hz: message.requested_hz,
            expected_dictionary_sha256: message.expected_dictionary_sha256
        })
    );
};

export const encode_subscribe_telemetry_response = (
    message: SubscribeTelemetryResponse
): Uint8Array => {
    return write(pb.SubscribeTelemetryResponse, {
        status: status_to_pb(message.status),
        granted_hz: require_uint32(message.granted_hz, "SubscribeTelemetryResponse.granted_hz"),
        dictionary_sha256: message.dictionary_sha256,
        max_signals_per_event: require_uint32(
            message.max_signals_per_event,
            "SubscribeTelemetryResponse.max_signals_per_event"
        )
    });
};

export const decode_subscribe_telemetry_response = (
    data: Uint8Array
): SubscribeTelemetryResponse | null => {
    return read(
        pb.SubscribeTelemetryResponse,
        "obduck.usb.SubscribeTelemetryResponse",
        data,
        (message) => ({
            status: status_or_default(message.status),
            granted_hz: message.granted_hz,
            dictionary_sha256: message.dictionary_sha256,
            max_signals_per_event: message.max_signals_per_event
        })
    );
};

export const encode_unsubscribe_telemetry_request = (): Uint8Array => new Uint8Array(0);

export const encode_unsubscribe_telemetry_response = (
    message: UnsubscribeTelemetryResponse
): Uint8Array => {
    return write(pb.UnsubscribeTelemetryResponse, {
        status: status_to_pb(message.status),
        was_subscribed: message.was_subscribed
    });
};

export const decode_unsubscribe_telemetry_response = (
    data: Uint8Array
): UnsubscribeTelemetryResponse | null => {
    return read(
        pb.UnsubscribeTelemetryResponse,
        "obduck.usb.UnsubscribeTelemetryResponse",
        data,
        (message) => ({
            status: status_or_default(message.status),
            was_subscribed: message.was_subscribed
        })
    );
};

/** Null when the event exceeds a schema bound. Telemetry is the one message the Console
 * builds at a rate, so an over-wide event is a caller's mistake to handle, not a throw
 * from inside a render loop. */
export const encode_telemetry_event = (message: TelemetryEvent): Uint8Array | null => {
    if (
        message.signals.length > BOUNDS.TELEMETRY_SIGNALS ||
        message.ages.length > BOUNDS.ACQUISITION_GROUPS
    ) {
        return null;
    }
    return write(pb.TelemetryEvent, {
        dictionary_sha256: message.dictionary_sha256,
        monotonic_us: require_uint64(message.monotonic_us, "TelemetryEvent.monotonic_us"),
        signals: message.signals.map((signal, index) => ({
            slot: require_uint32(signal.slot, `TelemetryEvent.signals[${String(index)}].slot`),
            value: require_float(signal.value, `TelemetryEvent.signals[${String(index)}].value`),
            acquisition_group: require_uint32(
                signal.acquisition_group,
                `TelemetryEvent.signals[${String(index)}].acquisition_group`
            ),
            valid: signal.valid
        })),
        ages: message.ages.map((age, index) => ({
            acquisition_group: require_uint32(
                age.acquisition_group,
                `TelemetryEvent.ages[${String(index)}].acquisition_group`
            ),
            age_ms: require_uint32(age.age_ms, `TelemetryEvent.ages[${String(index)}].age_ms`),
            stale: age.stale
        })),
        dropped_since_last: require_uint32(
            message.dropped_since_last,
            "TelemetryEvent.dropped_since_last"
        ),
        sequence: require_uint32(message.sequence, "TelemetryEvent.sequence")
    });
};

export const decode_telemetry_event = (data: Uint8Array): TelemetryEvent | null => {
    return read(pb.TelemetryEvent, "obduck.usb.TelemetryEvent", data, (message) => ({
        dictionary_sha256: message.dictionary_sha256,
        monotonic_us: message.monotonic_us,
        signals: message.signals.map((signal) => ({
            slot: signal.slot,
            value: signal.value,
            acquisition_group: signal.acquisition_group,
            valid: signal.valid
        })),
        ages: message.ages.map((age) => ({
            acquisition_group: age.acquisition_group,
            age_ms: age.age_ms,
            stale: age.stale
        })),
        dropped_since_last: message.dropped_since_last,
        sequence: message.sequence
    }));
};
