// The G2 payload messages against schema/testvectors/usb_messages_v1.json.
//
// The expected bytes in that file come from `protoc --encode`, so this checks the Console
// against the protobuf compiler rather than against the firmware. Every case is checked in
// both directions: protoc's bytes must decode into the expected fields, and the decoded
// message must re-encode to protoc's bytes exactly. Round-tripping alone would pass for a
// codec that is consistently wrong.

import { describe, expect, it } from "vitest";

import {
    as_array,
    as_object,
    field_of,
    find_case,
    hex_field,
    hex_from_bytes,
    load_vector,
    number_field,
    string_field
} from "./vector_corpus";
import type { JsonValue } from "./vector_corpus";
import {
    decode_abort_provision_request,
    decode_abort_provision_response,
    decode_begin_provision_request,
    decode_begin_provision_response,
    decode_commit_provision_request,
    decode_commit_provision_response,
    decode_get_provision_status_request,
    decode_get_provision_status_response,
    decode_get_status_request,
    decode_get_status_response,
    decode_hello_request,
    decode_hello_response,
    decode_response_preamble,
    decode_subscribe_telemetry_request,
    decode_subscribe_telemetry_response,
    decode_telemetry_event,
    decode_unsubscribe_telemetry_response,
    decode_write_provision_chunk_request,
    decode_write_provision_chunk_response,
    encode_abort_provision_request,
    encode_abort_provision_response,
    encode_begin_provision_request,
    encode_begin_provision_response,
    encode_commit_provision_request,
    encode_commit_provision_response,
    encode_get_provision_status_request,
    encode_get_provision_status_response,
    encode_get_status_request,
    encode_get_status_response,
    encode_hello_request,
    encode_hello_response,
    encode_subscribe_telemetry_request,
    encode_subscribe_telemetry_response,
    encode_telemetry_event,
    encode_unsubscribe_telemetry_response,
    encode_write_provision_chunk_request,
    encode_write_provision_chunk_response
} from "./messages";
import type { ResponseStatus } from "./messages";
import { object_field_mismatches } from "./object_corpus";
import {
    decode_abort_object_transfer_request,
    decode_abort_object_transfer_response,
    decode_begin_object_transfer_request,
    decode_begin_object_transfer_response,
    decode_commit_object_transfer_request,
    decode_commit_object_transfer_response,
    decode_get_object_status_request,
    decode_get_object_status_response,
    decode_get_object_transfer_status_request,
    decode_get_object_transfer_status_response,
    decode_identify_gauge_request,
    decode_identify_gauge_response,
    decode_write_object_chunk_request,
    decode_write_object_chunk_response,
    encode_abort_object_transfer_request,
    encode_begin_object_transfer_request,
    encode_commit_object_transfer_request,
    encode_get_object_status_request,
    encode_get_object_transfer_status_request,
    encode_identify_gauge_request,
    encode_write_object_chunk_request
} from "./object_messages";
import { BOUNDS, MAX_PAYLOAD_SIZE, MAX_PROVISION_CHUNK_BYTES, PROVISIONING_STATE } from "./usb_constants";

/** A protobuf varint, for building payloads by hand. */
const varint = (value: number): number[] => {
    const bytes: number[] = [];
    let rest = value;
    while (rest >= 0x80) {
        bytes.push((rest % 0x80) | 0x80);
        rest = Math.floor(rest / 0x80);
    }
    bytes.push(rest);
    return bytes;
};

interface RoundTripResult {
    decoded: boolean;
    encoded: Uint8Array | null;
}

interface Codec {
    round_trip: (data: Uint8Array) => RoundTripResult;
    /** A message the Console reads and never writes: decoded and compared field by field. */
    read_only?: true;
}

const codec = <MessageShape>(
    decode: (data: Uint8Array) => MessageShape | null,
    encode: (message: MessageShape) => Uint8Array | null
): Codec => ({
    round_trip: (data: Uint8Array): RoundTripResult => {
        const message = decode(data);
        if (message === null) {
            return { decoded: false, encoded: null };
        }
        return { decoded: true, encoded: encode(message) };
    }
});

/**
 * A response the Console only ever reads (D-094). No Console code writes one, so there is no
 * re-encoding to compare: its decoder must accept the bytes and read them into the case's fields,
 * every field, which is the comparison the object suite below makes. Re-encoding through the
 * generated codec would test ts-proto, which writes an empty packed run protoc omits.
 */
const read_only = (decode: (data: Uint8Array) => object | null): Codec => ({
    round_trip: (data: Uint8Array): RoundTripResult => ({ decoded: decode(data) !== null, encoded: null }),
    read_only: true
});

/** The request has no fields, so the decoder answers only whether the bytes are well formed. */
const read_transfer_status_request = (data: Uint8Array): object | null =>
    decode_get_object_transfer_status_request(data) ? {} : null;

/** The object transfer's and IdentifyGauge's decoders by message, for the field comparison. */
const OBJECT_DECODERS: Readonly<Record<string, (data: Uint8Array) => object | null>> = {
    "obduck.usb.BeginObjectTransferRequest": decode_begin_object_transfer_request,
    "obduck.usb.BeginObjectTransferResponse": decode_begin_object_transfer_response,
    "obduck.usb.WriteObjectChunkRequest": decode_write_object_chunk_request,
    "obduck.usb.WriteObjectChunkResponse": decode_write_object_chunk_response,
    "obduck.usb.GetObjectTransferStatusRequest": read_transfer_status_request,
    "obduck.usb.GetObjectTransferStatusResponse": decode_get_object_transfer_status_response,
    "obduck.usb.CommitObjectTransferRequest": decode_commit_object_transfer_request,
    "obduck.usb.CommitObjectTransferResponse": decode_commit_object_transfer_response,
    "obduck.usb.AbortObjectTransferRequest": decode_abort_object_transfer_request,
    "obduck.usb.AbortObjectTransferResponse": decode_abort_object_transfer_response,
    "obduck.usb.GetObjectStatusRequest": decode_get_object_status_request,
    "obduck.usb.GetObjectStatusResponse": decode_get_object_status_response,
    "obduck.usb.IdentifyGaugeRequest": decode_identify_gauge_request,
    "obduck.usb.IdentifyGaugeResponse": decode_identify_gauge_response
};

const CODECS: Readonly<Record<string, Codec>> = {
    "obduck.usb.HelloRequest": codec(decode_hello_request, encode_hello_request),
    "obduck.usb.HelloResponse": codec(decode_hello_response, encode_hello_response),
    "obduck.usb.GetStatusRequest": codec(
        (data) => (decode_get_status_request(data) ? {} : null),
        () => encode_get_status_request()
    ),
    "obduck.usb.GetStatusResponse": codec(decode_get_status_response, encode_get_status_response),
    "obduck.usb.BeginProvisionRequest": codec(
        decode_begin_provision_request,
        encode_begin_provision_request
    ),
    "obduck.usb.BeginProvisionResponse": codec(
        decode_begin_provision_response,
        encode_begin_provision_response
    ),
    "obduck.usb.WriteProvisionChunkRequest": codec(
        decode_write_provision_chunk_request,
        encode_write_provision_chunk_request
    ),
    "obduck.usb.WriteProvisionChunkResponse": codec(
        decode_write_provision_chunk_response,
        encode_write_provision_chunk_response
    ),
    "obduck.usb.GetProvisionStatusRequest": codec(
        decode_get_provision_status_request,
        encode_get_provision_status_request
    ),
    "obduck.usb.GetProvisionStatusResponse": codec(
        decode_get_provision_status_response,
        encode_get_provision_status_response
    ),
    "obduck.usb.CommitProvisionRequest": codec(
        decode_commit_provision_request,
        encode_commit_provision_request
    ),
    "obduck.usb.CommitProvisionResponse": codec(
        decode_commit_provision_response,
        encode_commit_provision_response
    ),
    "obduck.usb.AbortProvisionRequest": codec(
        decode_abort_provision_request,
        encode_abort_provision_request
    ),
    "obduck.usb.AbortProvisionResponse": codec(
        decode_abort_provision_response,
        encode_abort_provision_response
    ),
    "obduck.usb.SubscribeTelemetryRequest": codec(
        decode_subscribe_telemetry_request,
        encode_subscribe_telemetry_request
    ),
    "obduck.usb.SubscribeTelemetryResponse": codec(
        decode_subscribe_telemetry_response,
        encode_subscribe_telemetry_response
    ),
    "obduck.usb.UnsubscribeTelemetryResponse": codec(
        decode_unsubscribe_telemetry_response,
        encode_unsubscribe_telemetry_response
    ),
    "obduck.usb.TelemetryEvent": codec(decode_telemetry_event, encode_telemetry_event),
    // The object transfer and IdentifyGauge (D-094).
    "obduck.usb.BeginObjectTransferRequest": codec(decode_begin_object_transfer_request, encode_begin_object_transfer_request),
    "obduck.usb.BeginObjectTransferResponse": read_only(decode_begin_object_transfer_response),
    "obduck.usb.WriteObjectChunkRequest": codec(decode_write_object_chunk_request, encode_write_object_chunk_request),
    "obduck.usb.WriteObjectChunkResponse": read_only(decode_write_object_chunk_response),
    "obduck.usb.GetObjectTransferStatusRequest": codec(
        read_transfer_status_request,
        () => encode_get_object_transfer_status_request()
    ),
    "obduck.usb.GetObjectTransferStatusResponse": read_only(decode_get_object_transfer_status_response),
    "obduck.usb.CommitObjectTransferRequest": codec(decode_commit_object_transfer_request, encode_commit_object_transfer_request),
    "obduck.usb.CommitObjectTransferResponse": read_only(decode_commit_object_transfer_response),
    "obduck.usb.AbortObjectTransferRequest": codec(decode_abort_object_transfer_request, encode_abort_object_transfer_request),
    "obduck.usb.AbortObjectTransferResponse": read_only(decode_abort_object_transfer_response),
    "obduck.usb.GetObjectStatusRequest": codec(decode_get_object_status_request, encode_get_object_status_request),
    "obduck.usb.GetObjectStatusResponse": read_only(decode_get_object_status_response),
    "obduck.usb.IdentifyGaugeRequest": codec(decode_identify_gauge_request, encode_identify_gauge_request),
    "obduck.usb.IdentifyGaugeResponse": read_only(decode_identify_gauge_response),
    // Only ever seen nested. The corpus encodes it on its own, so it is nested here as field 1
    // of a response payload and read back through the preamble decoder, as the firmware's
    // runner does. Read bare, field 3 would be an unknown field of the preamble and skipped, and
    // the payload would fail for having no preamble rather than for the status's own bounds.
    "obduck.usb.ResponseStatus": codec(
        (data) => decode_response_preamble(Uint8Array.from([(1 << 3) | 2, ...varint(data.length), ...data])),
        () => null
    )
};

const file = load_vector("usb_messages_v1.json");
const cases = as_array(field_of(file, "cases"));

describe("every payload vector", () => {
    it.each(cases.map((entry) => [string_field(entry, "name"), entry] as const))(
        "%s decodes and re-encodes to protoc's exact bytes",
        (_name, entry) => {
            const message_name = string_field(entry, "message");
            const expected = hex_field(entry, "encoded_hex");
            const chosen = CODECS[message_name];

            // A vector nobody executes is worse than no vector.
            expect(chosen, `no codec for ${message_name}`).toBeDefined();

            const result = (chosen as Codec).round_trip(expected);
            expect(result.decoded).toBe(true);
            if ((chosen as Codec).read_only === true) {
                expect(object_mismatches(entry)).toStrictEqual([]);
                return;
            }
            expect(result.encoded).not.toBeNull();
            expect(hex_from_bytes(result.encoded as Uint8Array)).toBe(
                string_field(entry, "encoded_hex")
            );
        }
    );
});

/** DisplayObjectStatus.supported, the display values a Gauge's image draws (D-100), which the
 * corpus lists since GV2. The Console reads it from GV4 on; until then it is not compared. */
const without_display_support = (fields: JsonValue): JsonValue => {
    const copy: { [key: string]: JsonValue } = { ...as_object(fields) };
    const display = copy.display;
    if (display !== undefined && display !== null && typeof display === "object" && !Array.isArray(display)) {
        const rest: { [key: string]: JsonValue } = { ...display };
        delete rest.supported;
        copy.display = rest;
    }
    return copy;
};

/** What differs between an object-transfer message as the Console reads it and the case's
 * fields, the preamble included; empty when nothing does. */
const object_mismatches = (entry: JsonValue): string[] => {
    const decode = OBJECT_DECODERS[string_field(entry, "message")] as (data: Uint8Array) => object | null;
    const message = decode(hex_field(entry, "encoded_hex"));
    if (message === null) {
        return ["the Console's decoder refused the bytes"];
    }
    const fields = without_display_support(field_of(entry, "fields"));
    const out = object_field_mismatches(message, fields);
    if ("status" in message) {
        const status = message.status as ResponseStatus;
        const wanted = field_of(fields, "status");
        if (status.status !== number_field(wanted, "status") || status.detail_code !== number_field(wanted, "detail_code")
            || status.human_detail !== string_field(wanted, "human_detail")) {
            out.push(`status: ${JSON.stringify(status)}`);
        }
    }
    return out;
};

const object_cases = (group: string): (readonly [string, JsonValue])[] =>
    as_array(field_of(file, group))
        .filter((entry) => OBJECT_DECODERS[string_field(entry, "message")] !== undefined)
        .map((entry) => [string_field(entry, "name"), entry] as const);

describe("the object transfer and IdentifyGauge (D-094)", () => {
    it.each(object_cases("cases"))("%s reads into the fields the vector names", (_name, entry) => {
        expect(object_mismatches(entry)).toStrictEqual([]);
    });

    it.each(object_cases("tolerated"))("%s decodes with the known fields intact", (_name, entry) => {
        expect(object_mismatches(entry)).toStrictEqual([]);
    });

    it("has accepted, tolerated and rejected cases for every new message", () => {
        for (const message of Object.keys(OBJECT_DECODERS)) {
            for (const group of ["cases", "tolerated", "rejected"]) {
                const named = as_array(field_of(file, group)).filter((entry) => string_field(entry, "message") === message);
                expect(named.length, `${message} in ${group}`).toBeGreaterThan(0);
            }
        }
    });
});

describe("field-level decoding", () => {
    it("reads a Hello response into the fields the vector names", () => {
        const entry = find_case(cases, "hello_response_provisioned");
        const fields = field_of(entry, "fields");
        const message = decode_hello_response(hex_field(entry, "encoded_hex"));

        expect(message).not.toBeNull();
        const hello = message as NonNullable<typeof message>;
        expect(hello.status.status).toBe(number_field(field_of(fields, "status"), "status"));
        expect(hello.device_kind).toBe(number_field(fields, "device_kind"));
        expect(hello.hardware_revision).toBe(string_field(fields, "hardware_revision"));
        expect(hello.firmware_version).toBe(string_field(fields, "firmware_version"));
        expect(hello.supported?.max_major).toBe(
            number_field(field_of(fields, "supported"), "max_major")
        );
        expect(hex_from_bytes(hello.factory_wifi_mac)).toBe(
            string_field(fields, "factory_wifi_mac_hex")
        );
        expect(hex_from_bytes(hello.device_id)).toBe(string_field(fields, "device_id_hex"));
        expect(hello.project_revision).toBe(number_field(fields, "project_revision"));
        expect(hello.limits?.max_provision_chunk).toBe(MAX_PROVISION_CHUNK_BYTES);
        // Provisioned with clean staging, so the pending id is absent rather than zeroed.
        expect(hello.pending_transaction_id).toHaveLength(0);
    });

    it("reads FAULTED, the state appended for a stored configuration that failed at boot (D-087)", () => {
        const entry = find_case(cases, "hello_response_faulted");
        const hello = decode_hello_response(hex_field(entry, "encoded_hex"));
        expect(hello?.provisioning_state).toBe(PROVISIONING_STATE.FAULTED);
        expect(hello?.provisioning_state).toBe(number_field(field_of(entry, "fields"), "provisioning_state"));
        // It still names the kept project and revision.
        expect(hex_from_bytes(hello?.project_id ?? new Uint8Array(0))).toBe(string_field(field_of(entry, "fields"), "project_id_hex"));
        expect(hello?.project_revision).toBe(7);
    });

    it("reads a telemetry event with per-group ages and an invalid signal", () => {
        const entry = find_case(cases, "telemetry_event");
        const fields = field_of(entry, "fields");
        const event = decode_telemetry_event(hex_field(entry, "encoded_hex"));

        expect(event).not.toBeNull();
        const decoded = event as NonNullable<typeof event>;
        expect(hex_from_bytes(decoded.dictionary_sha256)).toBe(
            string_field(fields, "dictionary_sha256_hex")
        );
        expect(decoded.dictionary_sha256).toHaveLength(BOUNDS.SHA256);
        expect(decoded.monotonic_us).toBe(number_field(fields, "monotonic_us"));

        const expected_signals = as_array(field_of(fields, "signals"));
        expect(decoded.signals).toHaveLength(expected_signals.length);
        decoded.signals.forEach((signal, index) => {
            const expected = expected_signals[index];
            expect(signal.slot).toBe(number_field(expected as never, "slot"));
            expect(signal.value).toBeCloseTo(number_field(expected as never, "value"), 5);
        });

        // Invariant 2 on the wire: one group stale while the others are fresh.
        expect(decoded.ages[0]?.stale).toBe(false);
        expect(decoded.ages[2]?.stale).toBe(true);
        expect(decoded.ages[2]?.age_ms).toBe(1800);
        // A signal whose value is absent because 0.0 is the proto3 default is exactly why
        // `valid` exists: a consumer renders no-data, never a zero.
        expect(decoded.signals[2]?.valid).toBe(false);
        expect(decoded.signals[2]?.value).toBe(0);
    });

    it("reads the widest legal telemetry event and it still fits one record", () => {
        const entry = find_case(cases, "telemetry_event_max_width");
        const encoded = hex_field(entry, "encoded_hex");
        const event = decode_telemetry_event(encoded);

        expect(event).not.toBeNull();
        expect((event as NonNullable<typeof event>).signals).toHaveLength(
            BOUNDS.TELEMETRY_SIGNALS
        );
        expect((event as NonNullable<typeof event>).ages).toHaveLength(
            BOUNDS.ACQUISITION_GROUPS
        );
        expect(encoded.length).toBeLessThanOrEqual(MAX_PAYLOAD_SIZE);
    });

    it("reads a maximum provisioning chunk at exactly the frozen cap", () => {
        const entry = find_case(cases, "write_provision_chunk_request_max");
        const message = decode_write_provision_chunk_request(hex_field(entry, "encoded_hex"));
        expect(message).not.toBeNull();
        expect((message as NonNullable<typeof message>).data).toHaveLength(
            MAX_PROVISION_CHUNK_BYTES
        );
    });

    it("reads a refusal through the shared response preamble", () => {
        const entry = find_case(cases, "refusal_preamble_permission_denied");
        const encoded = hex_field(entry, "encoded_hex");

        // The same bytes read two ways: as the message the sender named, and as the preamble
        // a receiver that does not know that message can still read.
        expect(decode_hello_response(encoded)?.status.status).toBe(4);
        expect(decode_response_preamble(encoded)?.status).toBe(4);
        expect(decode_response_preamble(encoded)?.detail_code).toBe(1);
    });
});

describe("tolerance and rejection", () => {
    it.each(
        as_array(field_of(file, "tolerated")).map(
            (entry) => [string_field(entry, "name"), entry] as const
        )
    )("%s decodes with the known fields intact", (_name, entry) => {
        const fields = field_of(entry, "fields");
        if (string_field(entry, "message") === "obduck.usb.GetStatusResponse") {
            // D-091: an enum value with no name is its unsigned number, never a known value,
            // and a status that is not OK is a refusal.
            const status = decode_get_status_response(hex_field(entry, "encoded_hex"));
            expect(status).not.toBeNull();
            const preamble = field_of(fields, "status");
            expect(status?.status.status).toBe(number_field(preamble, "status"));
            expect(status?.status.detail_code).toBe(number_field(preamble, "detail_code"));
            expect(status?.status.status).not.toBe(0);
            return;
        }
        if (OBJECT_DECODERS[string_field(entry, "message")] !== undefined) {
            // Each is also named in the object transfer's suite above.
            expect(object_mismatches(entry)).toStrictEqual([]);
            return;
        }
        expect(string_field(entry, "message")).toBe("obduck.usb.HelloRequest");
        const message = decode_hello_request(hex_field(entry, "encoded_hex"));
        expect(message).not.toBeNull();
        expect((message as NonNullable<typeof message>).console_protocol_major).toBe(
            number_field(fields, "console_protocol_major")
        );
        expect((message as NonNullable<typeof message>).console_version).toBe(
            string_field(fields, "console_version")
        );
    });

    it.each(
        as_array(field_of(file, "rejected")).map(
            (entry) => [string_field(entry, "name"), entry] as const
        )
    )("%s fails to decode rather than truncating", (_name, entry) => {
        const message_name = string_field(entry, "message");
        const chosen = CODECS[message_name];
        expect(chosen, `no codec for ${message_name}`).toBeDefined();
        expect((chosen as Codec).round_trip(hex_field(entry, "encoded_hex")).decoded).toBe(false);
    });

    it("reads a ResponseStatus at exactly its bound through the nesting the rejected case uses", () => {
        // The control for string_field_over_bound: the same nesting must accept 96 characters, or
        // that case would pass by failing closed on something other than the bound.
        const status_codec = CODECS["obduck.usb.ResponseStatus"] as Codec;
        const exact = Uint8Array.from([(3 << 3) | 2, BOUNDS.HUMAN_DETAIL, ...new Array<number>(BOUNDS.HUMAN_DETAIL).fill(0x61)]);
        expect(status_codec.round_trip(exact).decoded).toBe(true);
    });

    it("refuses a bounded field one byte over its limit instead of shortening it", () => {
        const over = new Uint8Array([(8 << 3) | 2, 17, ...new Array<number>(17).fill(1)]);
        expect(decode_hello_response(over)).toBeNull();

        const exact = new Uint8Array([(8 << 3) | 2, 16, ...new Array<number>(16).fill(1)]);
        expect(decode_hello_response(exact)?.device_id).toHaveLength(BOUNDS.DEVICE_ID);
    });

    it("refuses a telemetry event with one signal more than the schema allows", () => {
        const signal = [(1 << 3) | 0, 1];
        const bytes: number[] = [];
        for (let index = 0; index <= BOUNDS.TELEMETRY_SIGNALS; index += 1) {
            bytes.push((3 << 3) | 2, signal.length, ...signal);
        }
        expect(decode_telemetry_event(Uint8Array.from(bytes))).toBeNull();
    });
});

describe("enum fields at or above 2^31", () => {
    // ts-proto reads every enum as int32, so a five-byte varint at or above 2^31 comes back from
    // the generated decoder as a negative number. The wire guard accepts it, because it holds a
    // 32-bit field to 32 bits unsigned, so the decoder must hand back the value on the wire.
    const HIGH_BIT = 0x80000000;
    const ALL_ONES = 0xffffffff;

    const nested = (field: number, inner: number[]): number[] => [(field << 3) | 2, inner.length, ...inner];

    const preamble_with = (status: number): Uint8Array => Uint8Array.from(nested(1, [0x08, ...varint(status)]));

    type StatusCarrier = (data: Uint8Array) => { status: ResponseStatus } | null;

    const RESPONSE_DECODERS: [string, StatusCarrier][] = [
        ["ResponsePreamble", (data) => {
            const status = decode_response_preamble(data);
            return status === null ? null : { status };
        }],
        ["HelloResponse", decode_hello_response],
        ["GetStatusResponse", decode_get_status_response],
        ["BeginProvisionResponse", decode_begin_provision_response],
        ["WriteProvisionChunkResponse", decode_write_provision_chunk_response],
        ["GetProvisionStatusResponse", decode_get_provision_status_response],
        ["CommitProvisionResponse", decode_commit_provision_response],
        ["AbortProvisionResponse", decode_abort_provision_response],
        ["SubscribeTelemetryResponse", decode_subscribe_telemetry_response],
        ["UnsubscribeTelemetryResponse", decode_unsubscribe_telemetry_response]
    ];

    it.each(RESPONSE_DECODERS)("%s reads the preamble's status code as the value on the wire", (_name, decode) => {
        for (const value of [HIGH_BIT, ALL_ONES]) {
            expect(decode(preamble_with(value))?.status.status).toBe(value);
        }
    });

    it("HelloResponse reads device_kind and provisioning_state as the values on the wire", () => {
        const hello = decode_hello_response(Uint8Array.from([
            (2 << 3) | 0, ...varint(HIGH_BIT),
            (6 << 3) | 0, ...varint(ALL_ONES)
        ]));
        expect(hello?.device_kind).toBe(HIGH_BIT);
        expect(hello?.provisioning_state).toBe(ALL_ONES);
    });

    it("GetStatusResponse reads provisioning_state and the report's can_mode as the values on the wire", () => {
        const status = decode_get_status_response(Uint8Array.from([
            ...nested(2, [(6 << 3) | 0, ...varint(ALL_ONES)]),
            (5 << 3) | 0, ...varint(HIGH_BIT)
        ]));
        expect(status?.report?.can_mode).toBe(ALL_ONES);
        expect(status?.provisioning_state).toBe(HIGH_BIT);
    });
});
