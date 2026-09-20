// Record framing against the committed vectors — the Console half of the same corpus the
// firmware component runs. Where the two disagree, the vector file is right.

import { describe, expect, it } from "vitest";

import {
    as_array,
    bytes_from_hex,
    field_of,
    find_case,
    has_field,
    hex_field,
    hex_from_bytes,
    load_vector,
    number_field,
    string_field,
    boolean_field
} from "./vector_corpus";
import {
    cobs_decode,
    cobs_encode,
    crc16_ccitt_false,
    encode_record,
    make_header,
    RECORD_ERROR,
    RecordReader,
    validate_record
} from "./framing";
import {
    FLAG_EVENT,
    FLAG_REQUEST,
    FLAG_RESPONSE,
    MAX_COBS_RECORD_SIZE,
    MAX_DECODED_RECORD_SIZE,
    MAX_PAYLOAD_SIZE,
    MAX_WIRE_RECORD_SIZE,
    MESSAGE_TYPE,
    MIN_DECODED_RECORD_SIZE
} from "./usb_constants";

const read_all = (stream: Uint8Array) => {
    const reader = new RecordReader();
    const outcomes = reader.push_chunk(stream);
    return { reader, outcomes };
};

describe("the single vector quoted in the specification", () => {
    it("reproduces exactly, byte for byte", () => {
        const vector = field_of(load_vector("usb_framing_v1.json"), "vector");
        const header_bytes = hex_field(vector, "header_hex");

        expect(crc16_ccitt_false(header_bytes)).toBe(0x7e01);
        expect(string_field(vector, "crc_value_hex")).toBe("7e01");

        const record = encode_record(
            make_header({
                message_type: MESSAGE_TYPE.HELLO,
                flags: FLAG_REQUEST,
                request_id: 1,
                payload_length: 0
            }),
            new Uint8Array(0)
        );
        expect(record).not.toBeNull();
        expect(hex_from_bytes(record as Uint8Array)).toBe(
            string_field(vector, "cobs_wire_record_hex")
        );

        const { outcomes } = read_all(record as Uint8Array);
        expect(outcomes).toHaveLength(1);
        expect(outcomes[0]?.status).toBe("record");
        expect(hex_from_bytes(outcomes[0]?.record ?? new Uint8Array(0))).toBe(
            string_field(vector, "decoded_record_hex")
        );
    });
});

describe("the positive framing corpus", () => {
    const cases = as_array(field_of(load_vector("usb_framing_cases_v1.json"), "cases"));

    it.each(cases.map((entry) => [string_field(entry, "name"), entry] as const))(
        "%s encodes to its committed wire bytes",
        (_name, entry) => {
            const expected_header = field_of(entry, "header");
            const payload = hex_field(entry, "payload_hex");
            const record = encode_record(
                make_header({
                    major: number_field(expected_header, "major"),
                    minor: number_field(expected_header, "minor"),
                    message_type: number_field(expected_header, "message_type"),
                    flags: number_field(expected_header, "flags"),
                    request_id: number_field(expected_header, "request_id"),
                    payload_length: payload.length
                }),
                payload
            );
            expect(record).not.toBeNull();
            expect(hex_from_bytes(record as Uint8Array)).toBe(
                string_field(entry, "cobs_wire_record_hex")
            );
        }
    );

    it.each(cases.map((entry) => [string_field(entry, "name"), entry] as const))(
        "%s decodes back to its header and payload",
        (_name, entry) => {
            const wire = hex_field(entry, "cobs_wire_record_hex");
            const { outcomes } = read_all(wire);

            expect(outcomes).toHaveLength(1);
            const outcome = outcomes[0];
            expect(outcome?.status).toBe("record");
            expect(outcome?.validation.error).toBe(RECORD_ERROR.NONE);
            expect(hex_from_bytes(outcome?.record ?? new Uint8Array(0))).toBe(
                string_field(entry, "decoded_record_hex")
            );

            const expected_header = field_of(entry, "header");
            const header = outcome?.validation.header;
            expect(header?.message_type).toBe(number_field(expected_header, "message_type"));
            expect(header?.flags).toBe(number_field(expected_header, "flags"));
            expect(header?.request_id).toBe(number_field(expected_header, "request_id"));
            expect(hex_from_bytes(outcome?.validation.payload ?? new Uint8Array(0))).toBe(
                string_field(entry, "payload_hex")
            );
        }
    );

    it("puts the largest legal record exactly on the frozen limits", () => {
        const entry = find_case(cases, "max_payload_2048_no_zeros");
        expect(hex_field(entry, "payload_hex")).toHaveLength(MAX_PAYLOAD_SIZE);
        expect(hex_field(entry, "decoded_record_hex")).toHaveLength(MAX_DECODED_RECORD_SIZE);
        expect(hex_field(entry, "cobs_wire_record_hex")).toHaveLength(MAX_WIRE_RECORD_SIZE);
    });
});

describe("the failure corpus", () => {
    const file = load_vector("usb_framing_failures_v1.json");
    const cases = as_array(field_of(file, "cases"));

    it.each(cases.map((entry) => [string_field(entry, "name"), entry] as const))(
        "%s is discarded for the specified reason",
        (_name, entry) => {
            const expected = field_of(entry, "expect");

            if (has_field(entry, "validate_only")) {
                const record = hex_field(entry, "decoded_record_hex");
                expect(validate_record(record).error).toBe(string_field(expected, "error"));
                return;
            }

            const { outcomes } = read_all(hex_field(entry, "wire_stream_hex"));
            expect(outcomes).toHaveLength(1);
            const outcome = outcomes[0];
            expect(outcome?.status).toBe("discarded");
            expect(outcome?.reason).toBe(string_field(expected, "reason"));
            if (has_field(expected, "error")) {
                expect(outcome?.validation.error).toBe(string_field(expected, "error"));
            }
            expect(outcome?.validation.version_reply_allowed).toBe(
                boolean_field(expected, "version_reply_allowed")
            );
        }
    );

    it("resynchronises at the next delimiter after garbage", () => {
        const resync = field_of(file, "resync");
        const { reader, outcomes } = read_all(hex_field(resync, "wire_stream_hex"));
        const records = outcomes.filter((outcome) => outcome.status === "record");
        const expected = field_of(resync, "expect");

        expect(records).toHaveLength(number_field(expected, "records"));
        expect(hex_from_bytes(records[0]?.record ?? new Uint8Array(0))).toBe(
            string_field(expected, "final_record_hex")
        );
        expect(reader.high_water).toBeLessThanOrEqual(MAX_COBS_RECORD_SIZE);
    });
});

describe("the order of the receive checks", () => {
    it("reports the earliest failing check, not the last", () => {
        // Bad magic AND bad flags AND a bad CRC. Magic is checked second, so that is what
        // must be reported: a receiver that blames the CRC here sends an operator looking
        // for a cable fault when the peer is speaking another protocol entirely.
        const record = new Uint8Array(MIN_DECODED_RECORD_SIZE);
        record[0] = 0x58;
        record[1] = 0x44;
        record[2] = 1;
        expect(validate_record(record).error).toBe(RECORD_ERROR.BAD_MAGIC);
    });

    it("puts an unsupported major ahead of a later flag failure", () => {
        const record = new Uint8Array(MIN_DECODED_RECORD_SIZE);
        record[0] = 0x4f;
        record[1] = 0x44;
        record[2] = 9;
        const validation = validate_record(record);
        expect(validation.error).toBe(RECORD_ERROR.UNSUPPORTED_MAJOR);
        expect(validation.version_reply_allowed).toBe(false);
    });

    it("calls a record one byte short of the header too short, not bad magic", () => {
        const validation = validate_record(new Uint8Array(MIN_DECODED_RECORD_SIZE - 1).fill(0xff));
        expect(validation.error).toBe(RECORD_ERROR.TOO_SHORT);
        expect(validation.header_parsed).toBe(false);
    });
});

describe("COBS and CRC", () => {
    it("round trips every length across the 254-byte run boundary", () => {
        for (const length of [0, 1, 2, 253, 254, 255, 256, 507, 508, 509, 1024, 2065, 2066]) {
            const input = new Uint8Array(length);
            for (let index = 0; index < length; index += 1) {
                input[index] = index % 7 === 3 ? 0 : (index % 255) + 1;
            }
            const encoded = cobs_encode(input);
            expect(encoded.length, `length ${length}`).toBeLessThanOrEqual(MAX_COBS_RECORD_SIZE);
            expect(Array.from(encoded).some((value) => value === 0), `length ${length}`).toBe(
                false
            );
            const decoded = cobs_decode(encoded);
            expect(decoded, `length ${length}`).not.toBeNull();
            expect(hex_from_bytes(decoded as Uint8Array)).toBe(hex_from_bytes(input));
        }
    });

    it("refuses malformed COBS rather than truncating it", () => {
        expect(cobs_decode(bytes_from_hex("05010200"))).toBeNull();
        expect(cobs_decode(new Uint8Array(0))).toBeNull();
        expect(cobs_decode(bytes_from_hex("ff01"))).toBeNull();
    });

    it("catches every single-bit flip in the committed header", () => {
        const header = hex_field(field_of(load_vector("usb_framing_v1.json"), "vector"), "header_hex");
        const expected = crc16_ccitt_false(header);
        for (let byte_index = 0; byte_index < header.length; byte_index += 1) {
            for (let bit = 0; bit < 8; bit += 1) {
                const corrupt = Uint8Array.from(header);
                corrupt[byte_index] = (corrupt[byte_index] ?? 0) ^ (1 << bit);
                expect(crc16_ccitt_false(corrupt)).not.toBe(expected);
            }
        }
    });
});

describe("the transmit side", () => {
    it("refuses an oversized payload rather than truncating it", () => {
        const payload = new Uint8Array(MAX_PAYLOAD_SIZE + 1).fill(0x41);
        const header = make_header({
            message_type: MESSAGE_TYPE.WRITE_PROVISION_CHUNK,
            flags: FLAG_REQUEST,
            request_id: 1,
            payload_length: payload.length
        });
        expect(encode_record(header, payload)).toBeNull();
    });

    it("refuses a header whose declared length disagrees with the payload", () => {
        // A transmitter that quietly corrects its caller hides the bug on the receiving end.
        const header = make_header({
            message_type: MESSAGE_TYPE.GET_STATUS,
            flags: FLAG_REQUEST,
            request_id: 5,
            payload_length: 4
        });
        expect(encode_record(header, new Uint8Array([1, 2]))).toBeNull();
    });

    it("writes an event with a zero request id and a response with the request's id", () => {
        const event = encode_record(
            make_header({
                message_type: MESSAGE_TYPE.TELEMETRY_EVENT,
                flags: FLAG_EVENT,
                request_id: 0,
                payload_length: 0
            }),
            new Uint8Array(0)
        );
        expect(event).not.toBeNull();
        const response = encode_record(
            make_header({
                message_type: MESSAGE_TYPE.GET_STATUS,
                flags: FLAG_RESPONSE,
                request_id: 0,
                payload_length: 0
            }),
            new Uint8Array(0)
        );
        // Encoding does not validate the flags/request-ID relationship; the receiver does,
        // and it must refuse this one.
        const { outcomes } = read_all(response as Uint8Array);
        expect(outcomes[0]?.validation.error).toBe(RECORD_ERROR.BAD_FLAGS);
    });
});

describe("the receiver's buffers", () => {
    it("never stores more than the frozen encoded limit", () => {
        const reader = new RecordReader();
        const before = reader.buffer_bytes;
        const flood = new Uint8Array(MAX_COBS_RECORD_SIZE * 4).fill(0x7f);

        const outcomes = reader.push_chunk(flood);
        expect(outcomes).toHaveLength(0);  // no delimiter, so nothing has been decided
        expect(reader.high_water).toBe(MAX_COBS_RECORD_SIZE);
        expect(reader.buffer_bytes).toBe(before);

        const tail = reader.push_chunk(new Uint8Array([0x00]));
        expect(tail).toHaveLength(1);
        expect(tail[0]?.reason).toBe("oversize");
    });
});
