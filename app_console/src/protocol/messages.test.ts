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
    field_of,
    find_case,
    hex_field,
    hex_from_bytes,
    load_vector,
    number_field,
    string_field
} from "./vector_corpus";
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
import { BOUNDS, MAX_PAYLOAD_SIZE, MAX_PROVISION_CHUNK_BYTES } from "./usb_constants";

interface RoundTripResult {
    decoded: boolean;
    encoded: Uint8Array | null;
}

interface Codec {
    round_trip: (data: Uint8Array) => RoundTripResult;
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
    "obduck.usb.ResponseStatus": codec(decode_response_preamble, () => null)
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
            expect(result.encoded).not.toBeNull();
            expect(hex_from_bytes(result.encoded as Uint8Array)).toBe(
                string_field(entry, "encoded_hex")
            );
        }
    );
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
        const message = decode_hello_request(hex_field(entry, "encoded_hex"));
        const fields = field_of(entry, "fields");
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
