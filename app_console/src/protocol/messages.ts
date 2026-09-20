// The gate-G2 payload messages from `schema/usb.proto`.
//
// Field numbers and bounds come from that file and from `schema/usb.options`; nothing here
// may be changed without changing them. A bounded field whose encoded value exceeds its bound
// is a decode failure, never a truncation — a truncated device id that still compares equal
// to something is how the wrong unit gets provisioned.
//
// Command payloads (step 7) and log payloads (step 8) are deliberately absent.

import { ProtoReader, ProtoWriter, WIRE_TYPE } from "./proto_wire";
import type { WireTypeValue } from "./proto_wire";
import { BOUNDS, DEVICE_ROLE, PROVISIONING_STATE, STATUS_CODE } from "./usb_constants";

const EMPTY = new Uint8Array(0);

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

const empty_hello_response = (): HelloResponse => ({
    status: empty_response_status(),
    device_kind: DEVICE_ROLE.UNSPECIFIED,
    hardware_revision: "",
    firmware_version: "",
    supported: null,
    provisioning_state: PROVISIONING_STATE.UNSPECIFIED,
    factory_wifi_mac: EMPTY,
    device_id: EMPTY,
    project_id: EMPTY,
    project_revision: 0,
    limits: null,
    pending_transaction_id: EMPTY
});

const empty_status_report = (): StatusReport => ({
    project_id: EMPTY,
    hub_device_id: EMPTY,
    project_revision: 0,
    state_revision: 0,
    boot_nonce: EMPTY,
    can_mode: 0,
    streaming: false,
    logging: false,
    storage_fault: false,
    configuration_fault: false,
    dictionary_sha256: EMPTY,
    last_error: 0,
    fw_version: "",
    uptime_us: 0
});

export const empty_bundle_manifest = (): BundleManifest => ({
    bundle_format_version: 0,
    target_device_id: EMPTY,
    target_hardware: "",
    project_id: EMPTY,
    project_revision: 0,
    encoded_size: 0,
    decoded_size_limit: 0,
    sha256: EMPTY
});

// --- decode helpers ----------------------------------------------------------

type FieldHandler = (
    reader: ProtoReader,
    field_number: number,
    wire_type: WireTypeValue
) => boolean;

// Every top-level decoder walks its fields through this, so they all get the same
// "unknown field is skipped" behaviour — which is what lets a newer minor add an optional
// field without breaking an older Console.
const read_fields = (data: Uint8Array, handler: FieldHandler): boolean => {
    const reader = new ProtoReader(data);
    for (;;) {
        const tag = reader.next();
        if (tag === null) {
            break;
        }
        if (!handler(reader, tag.field_number, tag.wire_type)) {
            return false;
        }
    }
    return !reader.failed;
};

const expect = <T>(wire_type: WireTypeValue, wanted: WireTypeValue, value: T | null): value is T =>
    wire_type === wanted && value !== null;

// --- ResponseStatus ----------------------------------------------------------

const encode_response_status_into = (writer: ProtoWriter, message: ResponseStatus): void => {
    writer.enum_field(1, message.status);
    writer.uint32_field(2, message.detail_code);
    writer.string_field(3, message.human_detail);
};

const encode_response_status = (message: ResponseStatus): Uint8Array => {
    const writer = new ProtoWriter();
    encode_response_status_into(writer, message);
    return writer.finish();
};

const decode_response_status = (reader: ProtoReader): ResponseStatus | null => {
    const message = empty_response_status();
    for (;;) {
        const tag = reader.next();
        if (tag === null) {
            break;
        }
        if (tag.field_number === 1 && tag.wire_type === WIRE_TYPE.VARINT) {
            const value = reader.read_uint32();
            if (value === null) {
                return null;
            }
            message.status = value;
        } else if (tag.field_number === 2 && tag.wire_type === WIRE_TYPE.VARINT) {
            const value = reader.read_uint32();
            if (value === null) {
                return null;
            }
            message.detail_code = value;
        } else if (tag.field_number === 3 && tag.wire_type === WIRE_TYPE.LENGTH) {
            const value = reader.read_string(BOUNDS.HUMAN_DETAIL);
            if (value === null) {
                return null;
            }
            message.human_detail = value;
        } else if (!reader.skip(tag.wire_type)) {
            return null;
        }
    }
    return reader.failed ? null : message;
};

/** A response payload carrying nothing but the preamble. Every response message has `status`
 * as field 1, so this is a valid encoding of any of them — which is what lets a refusal be
 * sent for a message type whose success payload the refuser never built. */
export const encode_status_only_payload = (status: ResponseStatus): Uint8Array => {
    const writer = new ProtoWriter();
    writer.message_field(1, encode_response_status(status));
    return writer.finish();
};

/** Reads field 1 of any response payload: the outcome of a response whose remaining fields
 * the Console does not understand. */
export const decode_response_preamble = (data: Uint8Array): ResponseStatus | null => {
    const reader = new ProtoReader(data);
    let found: ResponseStatus | null = null;
    for (;;) {
        const tag = reader.next();
        if (tag === null) {
            break;
        }
        if (tag.field_number === 1 && tag.wire_type === WIRE_TYPE.LENGTH) {
            const sub = reader.read_submessage();
            if (sub === null) {
                return null;
            }
            const status = decode_response_status(sub);
            if (status === null) {
                return null;
            }
            found = status;
        } else if (!reader.skip(tag.wire_type)) {
            return null;
        }
    }
    return reader.failed ? null : found;
};

// --- Hello -------------------------------------------------------------------

export const encode_hello_request = (message: HelloRequest): Uint8Array => {
    const writer = new ProtoWriter();
    writer.uint32_field(1, message.console_protocol_major);
    writer.uint32_field(2, message.console_protocol_minor);
    writer.string_field(3, message.console_version);
    return writer.finish();
};

export const decode_hello_request = (data: Uint8Array): HelloRequest | null => {
    const message = empty_hello_request();
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.console_protocol_major = value), true);
            }
            case 2: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.console_protocol_minor = value), true);
            }
            case 3: {
                const value = reader.read_string(BOUNDS.VERSION_STRING);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.console_version = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

const encode_protocol_range = (message: ProtocolRange): Uint8Array => {
    const writer = new ProtoWriter();
    writer.uint32_field(1, message.min_major);
    writer.uint32_field(2, message.max_major);
    writer.uint32_field(3, message.max_minor);
    return writer.finish();
};

const decode_protocol_range = (reader: ProtoReader): ProtocolRange | null => {
    const message: ProtocolRange = { min_major: 0, max_major: 0, max_minor: 0 };
    for (;;) {
        const tag = reader.next();
        if (tag === null) {
            break;
        }
        const value = tag.wire_type === WIRE_TYPE.VARINT ? reader.read_uint32() : null;
        if (tag.field_number === 1 && value !== null) {
            message.min_major = value;
        } else if (tag.field_number === 2 && value !== null) {
            message.max_major = value;
        } else if (tag.field_number === 3 && value !== null) {
            message.max_minor = value;
        } else if (value !== null) {
            continue;
        } else if (!reader.skip(tag.wire_type)) {
            return null;
        }
    }
    return reader.failed ? null : message;
};

const encode_size_limits = (message: SizeLimits): Uint8Array => {
    const writer = new ProtoWriter();
    writer.uint32_field(1, message.max_record_payload);
    writer.uint32_field(2, message.max_provision_chunk);
    writer.uint32_field(3, message.max_bundle_bytes);
    writer.uint32_field(4, message.max_pipelined_requests);
    writer.uint32_field(5, message.max_telemetry_signals);
    return writer.finish();
};

const decode_size_limits = (reader: ProtoReader): SizeLimits | null => {
    const message: SizeLimits = {
        max_record_payload: 0,
        max_provision_chunk: 0,
        max_bundle_bytes: 0,
        max_pipelined_requests: 0,
        max_telemetry_signals: 0
    };
    for (;;) {
        const tag = reader.next();
        if (tag === null) {
            break;
        }
        if (tag.wire_type !== WIRE_TYPE.VARINT) {
            if (!reader.skip(tag.wire_type)) {
                return null;
            }
            continue;
        }
        const value = reader.read_uint32();
        if (value === null) {
            return null;
        }
        switch (tag.field_number) {
            case 1:
                message.max_record_payload = value;
                break;
            case 2:
                message.max_provision_chunk = value;
                break;
            case 3:
                message.max_bundle_bytes = value;
                break;
            case 4:
                message.max_pipelined_requests = value;
                break;
            case 5:
                message.max_telemetry_signals = value;
                break;
            default:
                break;
        }
    }
    return reader.failed ? null : message;
};

export const encode_hello_response = (message: HelloResponse): Uint8Array => {
    const writer = new ProtoWriter();
    writer.message_field(1, encode_response_status(message.status));
    writer.enum_field(2, message.device_kind);
    writer.string_field(3, message.hardware_revision);
    writer.string_field(4, message.firmware_version);
    if (message.supported !== null) {
        writer.message_field(5, encode_protocol_range(message.supported));
    }
    writer.enum_field(6, message.provisioning_state);
    writer.bytes_field(7, message.factory_wifi_mac);
    writer.bytes_field(8, message.device_id);
    writer.bytes_field(9, message.project_id);
    writer.uint32_field(10, message.project_revision);
    if (message.limits !== null) {
        writer.message_field(11, encode_size_limits(message.limits));
    }
    writer.bytes_field(12, message.pending_transaction_id);
    return writer.finish();
};

export const decode_hello_response = (data: Uint8Array): HelloResponse | null => {
    const message = empty_hello_response();
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const status = decode_response_status(sub);
                if (status === null) {
                    return false;
                }
                message.status = status;
                return true;
            }
            case 2: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.device_kind = value), true);
            }
            case 3: {
                const value = reader.read_string(BOUNDS.HARDWARE_REVISION);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.hardware_revision = value), true);
            }
            case 4: {
                const value = reader.read_string(BOUNDS.VERSION_STRING);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.firmware_version = value), true);
            }
            case 5: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const range = decode_protocol_range(sub);
                if (range === null) {
                    return false;
                }
                message.supported = range;
                return true;
            }
            case 6: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.provisioning_state = value), true);
            }
            case 7: {
                const value = reader.read_bytes(BOUNDS.MAC_ADDRESS);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.factory_wifi_mac = value), true);
            }
            case 8: {
                const value = reader.read_bytes(BOUNDS.DEVICE_ID);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.device_id = value), true);
            }
            case 9: {
                const value = reader.read_bytes(BOUNDS.PROJECT_ID);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.project_id = value), true);
            }
            case 10: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.project_revision = value), true);
            }
            case 11: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const limits = decode_size_limits(sub);
                if (limits === null) {
                    return false;
                }
                message.limits = limits;
                return true;
            }
            case 12: {
                const value = reader.read_bytes(BOUNDS.TRANSACTION_ID);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.pending_transaction_id = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

// --- GetStatus ---------------------------------------------------------------

export const encode_get_status_request = (): Uint8Array => new Uint8Array(0);

export const decode_get_status_request = (data: Uint8Array): boolean =>
    read_fields(data, (reader, field_number, wire_type) => reader.skip(wire_type));

const encode_status_report = (message: StatusReport): Uint8Array => {
    const writer = new ProtoWriter();
    writer.bytes_field(1, message.project_id);
    writer.bytes_field(2, message.hub_device_id);
    writer.uint32_field(3, message.project_revision);
    writer.uint32_field(4, message.state_revision);
    writer.bytes_field(5, message.boot_nonce);
    writer.enum_field(6, message.can_mode);
    writer.bool_field(7, message.streaming);
    writer.bool_field(8, message.logging);
    writer.bool_field(9, message.storage_fault);
    writer.bool_field(10, message.configuration_fault);
    writer.bytes_field(11, message.dictionary_sha256);
    writer.uint32_field(12, message.last_error);
    writer.string_field(13, message.fw_version);
    writer.uint64_field(14, message.uptime_us);
    return writer.finish();
};

const decode_status_report = (reader: ProtoReader): StatusReport | null => {
    const message = empty_status_report();
    for (;;) {
        const tag = reader.next();
        if (tag === null) {
            break;
        }
        let ok = true;
        switch (tag.field_number) {
            case 1: {
                const value = reader.read_bytes(BOUNDS.PROJECT_ID);
                ok = expect(tag.wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.project_id = value), true);
                break;
            }
            case 2: {
                const value = reader.read_bytes(BOUNDS.DEVICE_ID);
                ok = expect(tag.wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.hub_device_id = value), true);
                break;
            }
            case 3: {
                const value = reader.read_uint32();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.project_revision = value), true);
                break;
            }
            case 4: {
                const value = reader.read_uint32();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.state_revision = value), true);
                break;
            }
            case 5: {
                const value = reader.read_bytes(BOUNDS.BOOT_NONCE);
                ok = expect(tag.wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.boot_nonce = value), true);
                break;
            }
            case 6: {
                const value = reader.read_uint32();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.can_mode = value), true);
                break;
            }
            case 7:
            case 8:
            case 9:
            case 10: {
                const value = reader.read_bool();
                if (!expect(tag.wire_type, WIRE_TYPE.VARINT, value)) {
                    ok = false;
                    break;
                }
                if (tag.field_number === 7) {
                    message.streaming = value;
                } else if (tag.field_number === 8) {
                    message.logging = value;
                } else if (tag.field_number === 9) {
                    message.storage_fault = value;
                } else {
                    message.configuration_fault = value;
                }
                break;
            }
            case 11: {
                const value = reader.read_bytes(BOUNDS.SHA256);
                ok = expect(tag.wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.dictionary_sha256 = value), true);
                break;
            }
            case 12: {
                const value = reader.read_uint32();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.last_error = value), true);
                break;
            }
            case 13: {
                const value = reader.read_string(BOUNDS.VERSION_STRING);
                ok = expect(tag.wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.fw_version = value), true);
                break;
            }
            case 14: {
                const value = reader.read_varint();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.uptime_us = value), true);
                break;
            }
            default:
                ok = reader.skip(tag.wire_type);
                break;
        }
        if (!ok) {
            return null;
        }
    }
    return reader.failed ? null : message;
};

export const encode_get_status_response = (message: GetStatusResponse): Uint8Array => {
    const writer = new ProtoWriter();
    writer.message_field(1, encode_response_status(message.status));
    if (message.report !== null) {
        writer.message_field(2, encode_status_report(message.report));
    }
    writer.bool_field(3, message.telemetry_subscription_active);
    writer.bool_field(4, message.log_read_session_active);
    writer.enum_field(5, message.provisioning_state);
    writer.bytes_field(6, message.pending_transaction_id);
    return writer.finish();
};

export const decode_get_status_response = (data: Uint8Array): GetStatusResponse | null => {
    const message: GetStatusResponse = {
        status: empty_response_status(),
        report: null,
        telemetry_subscription_active: false,
        log_read_session_active: false,
        provisioning_state: PROVISIONING_STATE.UNSPECIFIED,
        pending_transaction_id: EMPTY
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const status = decode_response_status(sub);
                if (status === null) {
                    return false;
                }
                message.status = status;
                return true;
            }
            case 2: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const report = decode_status_report(sub);
                if (report === null) {
                    return false;
                }
                message.report = report;
                return true;
            }
            case 3: {
                const value = reader.read_bool();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.telemetry_subscription_active = value), true);
            }
            case 4: {
                const value = reader.read_bool();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.log_read_session_active = value), true);
            }
            case 5: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.provisioning_state = value), true);
            }
            case 6: {
                const value = reader.read_bytes(BOUNDS.TRANSACTION_ID);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.pending_transaction_id = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

// --- provisioning ------------------------------------------------------------

const encode_bundle_manifest = (message: BundleManifest): Uint8Array => {
    const writer = new ProtoWriter();
    writer.uint32_field(1, message.bundle_format_version);
    writer.bytes_field(2, message.target_device_id);
    writer.string_field(3, message.target_hardware);
    writer.bytes_field(4, message.project_id);
    writer.uint32_field(5, message.project_revision);
    writer.uint64_field(6, message.encoded_size);
    writer.uint64_field(7, message.decoded_size_limit);
    writer.bytes_field(8, message.sha256);
    return writer.finish();
};

const decode_bundle_manifest = (reader: ProtoReader): BundleManifest | null => {
    const message = empty_bundle_manifest();
    for (;;) {
        const tag = reader.next();
        if (tag === null) {
            break;
        }
        let ok = true;
        switch (tag.field_number) {
            case 1: {
                const value = reader.read_uint32();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.bundle_format_version = value), true);
                break;
            }
            case 2: {
                const value = reader.read_bytes(BOUNDS.DEVICE_ID);
                ok = expect(tag.wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.target_device_id = value), true);
                break;
            }
            case 3: {
                const value = reader.read_string(BOUNDS.HARDWARE_STRING);
                ok = expect(tag.wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.target_hardware = value), true);
                break;
            }
            case 4: {
                const value = reader.read_bytes(BOUNDS.PROJECT_ID);
                ok = expect(tag.wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.project_id = value), true);
                break;
            }
            case 5: {
                const value = reader.read_uint32();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.project_revision = value), true);
                break;
            }
            case 6: {
                const value = reader.read_varint();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.encoded_size = value), true);
                break;
            }
            case 7: {
                const value = reader.read_varint();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.decoded_size_limit = value), true);
                break;
            }
            case 8: {
                const value = reader.read_bytes(BOUNDS.SHA256);
                ok = expect(tag.wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.sha256 = value), true);
                break;
            }
            default:
                ok = reader.skip(tag.wire_type);
                break;
        }
        if (!ok) {
            return null;
        }
    }
    return reader.failed ? null : message;
};

export const encode_begin_provision_request = (message: BeginProvisionRequest): Uint8Array => {
    const writer = new ProtoWriter();
    writer.bytes_field(1, message.transaction_id);
    if (message.manifest !== null) {
        writer.message_field(2, encode_bundle_manifest(message.manifest));
    }
    writer.bool_field(3, message.replace_pending);
    return writer.finish();
};

export const decode_begin_provision_request = (
    data: Uint8Array
): BeginProvisionRequest | null => {
    const message: BeginProvisionRequest = {
        transaction_id: EMPTY,
        manifest: null,
        replace_pending: false
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                const value = reader.read_bytes(BOUNDS.TRANSACTION_ID);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.transaction_id = value), true);
            }
            case 2: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const manifest = decode_bundle_manifest(sub);
                if (manifest === null) {
                    return false;
                }
                message.manifest = manifest;
                return true;
            }
            case 3: {
                const value = reader.read_bool();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.replace_pending = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

export const encode_begin_provision_response = (
    message: BeginProvisionResponse
): Uint8Array => {
    const writer = new ProtoWriter();
    writer.message_field(1, encode_response_status(message.status));
    writer.bytes_field(2, message.transaction_id);
    writer.uint32_field(3, message.next_offset);
    writer.uint32_field(4, message.max_chunk_bytes);
    writer.bool_field(5, message.resumed);
    return writer.finish();
};

export const decode_begin_provision_response = (
    data: Uint8Array
): BeginProvisionResponse | null => {
    const message: BeginProvisionResponse = {
        status: empty_response_status(),
        transaction_id: EMPTY,
        next_offset: 0,
        max_chunk_bytes: 0,
        resumed: false
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const status = decode_response_status(sub);
                if (status === null) {
                    return false;
                }
                message.status = status;
                return true;
            }
            case 2: {
                const value = reader.read_bytes(BOUNDS.TRANSACTION_ID);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.transaction_id = value), true);
            }
            case 3: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.next_offset = value), true);
            }
            case 4: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.max_chunk_bytes = value), true);
            }
            case 5: {
                const value = reader.read_bool();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.resumed = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

export const encode_write_provision_chunk_request = (
    message: WriteProvisionChunkRequest
): Uint8Array => {
    const writer = new ProtoWriter();
    writer.bytes_field(1, message.transaction_id);
    writer.uint32_field(2, message.offset);
    writer.bytes_field(3, message.data);
    return writer.finish();
};

export const decode_write_provision_chunk_request = (
    data: Uint8Array
): WriteProvisionChunkRequest | null => {
    const message: WriteProvisionChunkRequest = {
        transaction_id: EMPTY,
        offset: 0,
        data: EMPTY
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                const value = reader.read_bytes(BOUNDS.TRANSACTION_ID);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.transaction_id = value), true);
            }
            case 2: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.offset = value), true);
            }
            case 3: {
                const value = reader.read_bytes(BOUNDS.CHUNK_DATA);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.data = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

export const encode_write_provision_chunk_response = (
    message: WriteProvisionChunkResponse
): Uint8Array => {
    const writer = new ProtoWriter();
    writer.message_field(1, encode_response_status(message.status));
    writer.uint32_field(2, message.next_offset);
    writer.bool_field(3, message.duplicate_accepted);
    return writer.finish();
};

export const decode_write_provision_chunk_response = (
    data: Uint8Array
): WriteProvisionChunkResponse | null => {
    const message: WriteProvisionChunkResponse = {
        status: empty_response_status(),
        next_offset: 0,
        duplicate_accepted: false
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const status = decode_response_status(sub);
                if (status === null) {
                    return false;
                }
                message.status = status;
                return true;
            }
            case 2: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.next_offset = value), true);
            }
            case 3: {
                const value = reader.read_bool();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.duplicate_accepted = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

export const encode_get_provision_status_request = (
    message: GetProvisionStatusRequest
): Uint8Array => {
    const writer = new ProtoWriter();
    writer.bytes_field(1, message.transaction_id);
    return writer.finish();
};

export const decode_get_provision_status_request = (
    data: Uint8Array
): GetProvisionStatusRequest | null => {
    const message: GetProvisionStatusRequest = { transaction_id: EMPTY };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        if (field_number === 1) {
            const value = reader.read_bytes(BOUNDS.TRANSACTION_ID);
            return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                ((message.transaction_id = value), true);
        }
        return reader.skip(wire_type);
    });
    return ok ? message : null;
};

export const encode_get_provision_status_response = (
    message: GetProvisionStatusResponse
): Uint8Array => {
    const writer = new ProtoWriter();
    writer.message_field(1, encode_response_status(message.status));
    writer.bool_field(2, message.transaction_active);
    writer.bytes_field(3, message.transaction_id);
    writer.bytes_field(4, message.manifest_sha256);
    writer.uint32_field(5, message.next_offset);
    writer.uint64_field(6, message.declared_size);
    return writer.finish();
};

export const decode_get_provision_status_response = (
    data: Uint8Array
): GetProvisionStatusResponse | null => {
    const message: GetProvisionStatusResponse = {
        status: empty_response_status(),
        transaction_active: false,
        transaction_id: EMPTY,
        manifest_sha256: EMPTY,
        next_offset: 0,
        declared_size: 0
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const status = decode_response_status(sub);
                if (status === null) {
                    return false;
                }
                message.status = status;
                return true;
            }
            case 2: {
                const value = reader.read_bool();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.transaction_active = value), true);
            }
            case 3: {
                const value = reader.read_bytes(BOUNDS.TRANSACTION_ID);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.transaction_id = value), true);
            }
            case 4: {
                const value = reader.read_bytes(BOUNDS.SHA256);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.manifest_sha256 = value), true);
            }
            case 5: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.next_offset = value), true);
            }
            case 6: {
                const value = reader.read_varint();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.declared_size = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

export const encode_commit_provision_request = (
    message: CommitProvisionRequest
): Uint8Array => {
    const writer = new ProtoWriter();
    writer.bytes_field(1, message.transaction_id);
    writer.bytes_field(2, message.sha256);
    writer.uint64_field(3, message.encoded_size);
    return writer.finish();
};

export const decode_commit_provision_request = (
    data: Uint8Array
): CommitProvisionRequest | null => {
    const message: CommitProvisionRequest = {
        transaction_id: EMPTY,
        sha256: EMPTY,
        encoded_size: 0
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                const value = reader.read_bytes(BOUNDS.TRANSACTION_ID);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.transaction_id = value), true);
            }
            case 2: {
                const value = reader.read_bytes(BOUNDS.SHA256);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.sha256 = value), true);
            }
            case 3: {
                const value = reader.read_varint();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.encoded_size = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

export const encode_commit_provision_response = (
    message: CommitProvisionResponse
): Uint8Array => {
    const writer = new ProtoWriter();
    writer.message_field(1, encode_response_status(message.status));
    writer.uint32_field(2, message.activated_project_revision);
    writer.bool_field(3, message.reboot_required);
    writer.bool_field(4, message.already_active);
    return writer.finish();
};

export const decode_commit_provision_response = (
    data: Uint8Array
): CommitProvisionResponse | null => {
    const message: CommitProvisionResponse = {
        status: empty_response_status(),
        activated_project_revision: 0,
        reboot_required: false,
        already_active: false
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const status = decode_response_status(sub);
                if (status === null) {
                    return false;
                }
                message.status = status;
                return true;
            }
            case 2: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.activated_project_revision = value), true);
            }
            case 3: {
                const value = reader.read_bool();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.reboot_required = value), true);
            }
            case 4: {
                const value = reader.read_bool();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.already_active = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

export const encode_abort_provision_request = (message: AbortProvisionRequest): Uint8Array => {
    const writer = new ProtoWriter();
    writer.bytes_field(1, message.transaction_id);
    return writer.finish();
};

export const decode_abort_provision_request = (
    data: Uint8Array
): AbortProvisionRequest | null => {
    const message: AbortProvisionRequest = { transaction_id: EMPTY };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        if (field_number === 1) {
            const value = reader.read_bytes(BOUNDS.TRANSACTION_ID);
            return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                ((message.transaction_id = value), true);
        }
        return reader.skip(wire_type);
    });
    return ok ? message : null;
};

export const encode_abort_provision_response = (
    message: AbortProvisionResponse
): Uint8Array => {
    const writer = new ProtoWriter();
    writer.message_field(1, encode_response_status(message.status));
    writer.bool_field(2, message.staging_cleared);
    return writer.finish();
};

export const decode_abort_provision_response = (
    data: Uint8Array
): AbortProvisionResponse | null => {
    const message: AbortProvisionResponse = {
        status: empty_response_status(),
        staging_cleared: false
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const status = decode_response_status(sub);
                if (status === null) {
                    return false;
                }
                message.status = status;
                return true;
            }
            case 2: {
                const value = reader.read_bool();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.staging_cleared = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

// --- telemetry ---------------------------------------------------------------

export const encode_subscribe_telemetry_request = (
    message: SubscribeTelemetryRequest
): Uint8Array => {
    const writer = new ProtoWriter();
    writer.uint32_field(1, message.requested_hz);
    writer.bytes_field(2, message.expected_dictionary_sha256);
    return writer.finish();
};

export const decode_subscribe_telemetry_request = (
    data: Uint8Array
): SubscribeTelemetryRequest | null => {
    const message: SubscribeTelemetryRequest = {
        requested_hz: 0,
        expected_dictionary_sha256: EMPTY
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.requested_hz = value), true);
            }
            case 2: {
                const value = reader.read_bytes(BOUNDS.SHA256);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.expected_dictionary_sha256 = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

export const encode_subscribe_telemetry_response = (
    message: SubscribeTelemetryResponse
): Uint8Array => {
    const writer = new ProtoWriter();
    writer.message_field(1, encode_response_status(message.status));
    writer.uint32_field(2, message.granted_hz);
    writer.bytes_field(3, message.dictionary_sha256);
    writer.uint32_field(4, message.max_signals_per_event);
    return writer.finish();
};

export const decode_subscribe_telemetry_response = (
    data: Uint8Array
): SubscribeTelemetryResponse | null => {
    const message: SubscribeTelemetryResponse = {
        status: empty_response_status(),
        granted_hz: 0,
        dictionary_sha256: EMPTY,
        max_signals_per_event: 0
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const status = decode_response_status(sub);
                if (status === null) {
                    return false;
                }
                message.status = status;
                return true;
            }
            case 2: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.granted_hz = value), true);
            }
            case 3: {
                const value = reader.read_bytes(BOUNDS.SHA256);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.dictionary_sha256 = value), true);
            }
            case 4: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.max_signals_per_event = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

export const encode_unsubscribe_telemetry_request = (): Uint8Array => new Uint8Array(0);

export const encode_unsubscribe_telemetry_response = (
    message: UnsubscribeTelemetryResponse
): Uint8Array => {
    const writer = new ProtoWriter();
    writer.message_field(1, encode_response_status(message.status));
    writer.bool_field(2, message.was_subscribed);
    return writer.finish();
};

export const decode_unsubscribe_telemetry_response = (
    data: Uint8Array
): UnsubscribeTelemetryResponse | null => {
    const message: UnsubscribeTelemetryResponse = {
        status: empty_response_status(),
        was_subscribed: false
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                if (wire_type !== WIRE_TYPE.LENGTH) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const status = decode_response_status(sub);
                if (status === null) {
                    return false;
                }
                message.status = status;
                return true;
            }
            case 2: {
                const value = reader.read_bool();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.was_subscribed = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};

const encode_telemetry_signal = (message: TelemetrySignal): Uint8Array => {
    const writer = new ProtoWriter();
    writer.uint32_field(1, message.slot);
    writer.float_field(2, message.value);
    writer.uint32_field(3, message.acquisition_group);
    writer.bool_field(4, message.valid);
    return writer.finish();
};

const decode_telemetry_signal = (reader: ProtoReader): TelemetrySignal | null => {
    const message: TelemetrySignal = {
        slot: 0,
        value: 0,
        acquisition_group: 0,
        valid: false
    };
    for (;;) {
        const tag = reader.next();
        if (tag === null) {
            break;
        }
        let ok = true;
        switch (tag.field_number) {
            case 1: {
                const value = reader.read_uint32();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.slot = value), true);
                break;
            }
            case 2: {
                const value = reader.read_float();
                ok = expect(tag.wire_type, WIRE_TYPE.FIXED32, value) &&
                    ((message.value = value), true);
                break;
            }
            case 3: {
                const value = reader.read_uint32();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.acquisition_group = value), true);
                break;
            }
            case 4: {
                const value = reader.read_bool();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.valid = value), true);
                break;
            }
            default:
                ok = reader.skip(tag.wire_type);
                break;
        }
        if (!ok) {
            return null;
        }
    }
    return reader.failed ? null : message;
};

const encode_acquisition_age = (message: AcquisitionAge): Uint8Array => {
    const writer = new ProtoWriter();
    writer.uint32_field(1, message.acquisition_group);
    writer.uint32_field(2, message.age_ms);
    writer.bool_field(3, message.stale);
    return writer.finish();
};

const decode_acquisition_age = (reader: ProtoReader): AcquisitionAge | null => {
    const message: AcquisitionAge = { acquisition_group: 0, age_ms: 0, stale: false };
    for (;;) {
        const tag = reader.next();
        if (tag === null) {
            break;
        }
        let ok = true;
        switch (tag.field_number) {
            case 1: {
                const value = reader.read_uint32();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.acquisition_group = value), true);
                break;
            }
            case 2: {
                const value = reader.read_uint32();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.age_ms = value), true);
                break;
            }
            case 3: {
                const value = reader.read_bool();
                ok = expect(tag.wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.stale = value), true);
                break;
            }
            default:
                ok = reader.skip(tag.wire_type);
                break;
        }
        if (!ok) {
            return null;
        }
    }
    return reader.failed ? null : message;
};

export const encode_telemetry_event = (message: TelemetryEvent): Uint8Array | null => {
    if (
        message.signals.length > BOUNDS.TELEMETRY_SIGNALS ||
        message.ages.length > BOUNDS.ACQUISITION_GROUPS
    ) {
        return null;
    }
    const writer = new ProtoWriter();
    writer.bytes_field(1, message.dictionary_sha256);
    writer.uint64_field(2, message.monotonic_us);
    for (const signal of message.signals) {
        writer.message_field(3, encode_telemetry_signal(signal));
    }
    for (const age of message.ages) {
        writer.message_field(4, encode_acquisition_age(age));
    }
    writer.uint32_field(5, message.dropped_since_last);
    writer.uint32_field(6, message.sequence);
    return writer.finish();
};

export const decode_telemetry_event = (data: Uint8Array): TelemetryEvent | null => {
    const message: TelemetryEvent = {
        dictionary_sha256: EMPTY,
        monotonic_us: 0,
        signals: [],
        ages: [],
        dropped_since_last: 0,
        sequence: 0
    };
    const ok = read_fields(data, (reader, field_number, wire_type) => {
        switch (field_number) {
            case 1: {
                const value = reader.read_bytes(BOUNDS.SHA256);
                return expect(wire_type, WIRE_TYPE.LENGTH, value) &&
                    ((message.dictionary_sha256 = value), true);
            }
            case 2: {
                const value = reader.read_varint();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.monotonic_us = value), true);
            }
            case 3: {
                // More entries than the schema allows is a decode failure, not a silent drop:
                // a consumer that renders a truncated event renders something the publisher
                // did not send.
                if (wire_type !== WIRE_TYPE.LENGTH ||
                    message.signals.length >= BOUNDS.TELEMETRY_SIGNALS) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const signal = decode_telemetry_signal(sub);
                if (signal === null) {
                    return false;
                }
                message.signals.push(signal);
                return true;
            }
            case 4: {
                if (wire_type !== WIRE_TYPE.LENGTH ||
                    message.ages.length >= BOUNDS.ACQUISITION_GROUPS) {
                    return false;
                }
                const sub = reader.read_submessage();
                if (sub === null) {
                    return false;
                }
                const age = decode_acquisition_age(sub);
                if (age === null) {
                    return false;
                }
                message.ages.push(age);
                return true;
            }
            case 5: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.dropped_since_last = value), true);
            }
            case 6: {
                const value = reader.read_uint32();
                return expect(wire_type, WIRE_TYPE.VARINT, value) &&
                    ((message.sequence = value), true);
            }
            default:
                return reader.skip(wire_type);
        }
    });
    return ok ? message : null;
};
