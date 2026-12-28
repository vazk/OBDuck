// The object transfer's codec against `schema/testvectors/usb_object_exchanges_v1.json`.
//
// Every request in the corpus is decoded by the Console's request decoder and re-encoded by its
// encoder to the corpus's bytes, unless the Console refuses to build it at all (an identifier of
// the wrong length, a missing manifest) or the corpus wrote raw bytes no message encodes. Every
// answer is decoded by the Console's response decoder and compared, status, detail and every
// field, under the corpus's `comparison` rules. The session's half is
// `../display_install/object_exchanges.test.ts`.

import { describe, expect, it } from "vitest";

import { inspect } from "./wire_guard";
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
    encode_write_object_chunk_request,
    clamp_identify_duration
} from "./object_messages";
import type { ResponseStatus } from "./messages";
import { object_field_mismatches, object_request_steps, OBJECT_SCENARIOS } from "./object_corpus";
import type { ObjectRequestStep } from "./object_corpus";
import { BOUNDS, MESSAGE_TYPE, STATUS_CODE } from "./usb_constants";
import { as_object, hex_from_bytes } from "./vector_corpus";
import type { JsonValue } from "./vector_corpus";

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

interface TypeCodec {
    request: string;
    response: string;
    /** Decoded and re-encoded; null when the decoder refused the bytes. */
    reencode(payload: Uint8Array): Uint8Array | null;
    decode_response(payload: Uint8Array): ({ status: ResponseStatus } & object) | null;
}

const reencode_with = <T>(decode: (data: Uint8Array) => T | null, encode: (message: T) => Uint8Array) =>
    (payload: Uint8Array): Uint8Array | null => {
        const message = decode(payload);
        return message === null ? null : encode(message);
    };

const CODECS: Readonly<Record<number, TypeCodec>> = {
    [MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER]: {
        request: "obduck.usb.BeginObjectTransferRequest",
        response: "obduck.usb.BeginObjectTransferResponse",
        reencode: reencode_with(decode_begin_object_transfer_request, encode_begin_object_transfer_request),
        decode_response: decode_begin_object_transfer_response
    },
    [MESSAGE_TYPE.WRITE_OBJECT_CHUNK]: {
        request: "obduck.usb.WriteObjectChunkRequest",
        response: "obduck.usb.WriteObjectChunkResponse",
        reencode: reencode_with(decode_write_object_chunk_request, encode_write_object_chunk_request),
        decode_response: decode_write_object_chunk_response
    },
    [MESSAGE_TYPE.GET_OBJECT_TRANSFER_STATUS]: {
        request: "obduck.usb.GetObjectTransferStatusRequest",
        response: "obduck.usb.GetObjectTransferStatusResponse",
        reencode: (payload) => (decode_get_object_transfer_status_request(payload) ? encode_get_object_transfer_status_request() : null),
        decode_response: decode_get_object_transfer_status_response
    },
    [MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER]: {
        request: "obduck.usb.CommitObjectTransferRequest",
        response: "obduck.usb.CommitObjectTransferResponse",
        reencode: reencode_with(decode_commit_object_transfer_request, encode_commit_object_transfer_request),
        decode_response: decode_commit_object_transfer_response
    },
    [MESSAGE_TYPE.ABORT_OBJECT_TRANSFER]: {
        request: "obduck.usb.AbortObjectTransferRequest",
        response: "obduck.usb.AbortObjectTransferResponse",
        reencode: reencode_with(decode_abort_object_transfer_request, encode_abort_object_transfer_request),
        decode_response: decode_abort_object_transfer_response
    },
    [MESSAGE_TYPE.GET_OBJECT_STATUS]: {
        request: "obduck.usb.GetObjectStatusRequest",
        response: "obduck.usb.GetObjectStatusResponse",
        reencode: reencode_with(decode_get_object_status_request, encode_get_object_status_request),
        decode_response: decode_get_object_status_response
    },
    [MESSAGE_TYPE.IDENTIFY_GAUGE]: {
        request: "obduck.usb.IdentifyGaugeRequest",
        response: "obduck.usb.IdentifyGaugeResponse",
        reencode: reencode_with(decode_identify_gauge_request, encode_identify_gauge_request),
        decode_response: decode_identify_gauge_response
    }
};

const codec_for = (step: ObjectRequestStep): TypeCodec => {
    const codec = CODECS[step.message_type];
    if (codec === undefined) {
        throw new Error(`${step.scenario}/${step.name}: no codec for type ${String(step.message_type)}`);
    }
    return codec;
};

/**
 * Requests the corpus sends that the Console's encoder refuses to build, by the reason it
 * refuses. A device must refuse them too; the Console never gets as far as asking.
 */
const REFUSED_AT_THE_DESK: Readonly<Record<string, RegExp>> = {
    "begin_refusals/transaction_id_15_bytes": /transaction_id must be 16 bytes/u,
    "begin_refusals/no_manifest": /manifest is required/u,
    "begin_refusals/sha256_31_bytes": /sha256 must be 32 bytes/u,
    "begin_refusals/target_id_15_bytes": /target_device_id must be 16 bytes/u
};

const every_step = OBJECT_SCENARIOS.flatMap(object_request_steps);
const label = (step: ObjectRequestStep): string => `${step.scenario}/${step.name}`;

describe("the object transfer's requests, as the corpus encodes them", () => {
    it.each(every_step.map((step) => [label(step), step] as const))("%s", (name, step) => {
        const codec = codec_for(step);
        if (step.raw_payload) {
            // Bytes no message encodes. The Console's own decoder refuses them, so no Console
            // call could have produced them.
            expect(inspect(step.payload, codec.request)).not.toBeNull();
            expect(codec.reencode(step.payload)).toBeNull();
            return;
        }
        expect(inspect(step.payload, codec.request), name).toBeNull();
        const refused = REFUSED_AT_THE_DESK[name];
        if (refused !== undefined) {
            expect(() => codec.reencode(step.payload)).toThrow(refused);
            return;
        }
        const bytes = codec.reencode(step.payload);
        expect(bytes === null ? null : hex_from_bytes(bytes)).toBe(hex_from_bytes(step.payload));
    });

    it("refuses at the desk only the requests it names", () => {
        const names = new Set(every_step.map(label));
        expect(Object.keys(REFUSED_AT_THE_DESK).every((name) => names.has(name))).toBe(true);
        expect(every_step.filter((step) => step.raw_payload).map(label)).toStrictEqual([
            "begin_refusals/malformed",
            "commit_staging_rules/malformed"
        ]);
    });
});

describe("the object transfer's answers, as the corpus encodes them", () => {
    it.each(every_step.map((step) => [label(step), step] as const))("%s", (name, step) => {
        const codec = codec_for(step);
        expect(inspect(step.response, codec.response), name).toBeNull();
        const decoded = codec.decode_response(step.response);
        expect(decoded, name).not.toBeNull();
        if (decoded === null) {
            return;
        }
        expect(decoded.status.status).toBe(step.expect.status);
        expect(decoded.status.detail_code).toBe(step.expect.detail_code);
        if (step.expect.human_detail_starts_with !== null) {
            expect(decoded.status.human_detail.startsWith(step.expect.human_detail_starts_with)).toBe(true);
        }
        // A refusal is the preamble alone, so every other field is default; an OK answer is the
        // listed fields exactly.
        const fields = step.expect.status === STATUS_CODE.OK ? without_display_support(step.expect.fields) : {};
        expect(object_field_mismatches(decoded, fields)).toStrictEqual([]);
    });

    it("covers every new type, with OK answers and refusals", () => {
        const types = new Set(every_step.map((step) => step.message_type));
        expect([...types].sort((a, b) => a - b)).toStrictEqual(Object.keys(CODECS).map(Number).sort((a, b) => a - b));
        expect(every_step.length).toBeGreaterThan(140);
    });
});

describe("the wire guard over GetObjectStatusResponse.supported_formats, the schema's one repeated scalar", () => {
    // status {} object_type: 3, then supported_formats in the form under test.
    const preamble = [0x0a, 0x00, 0x10, 0x03];
    const packed = (count: number): Uint8Array => Uint8Array.from([...preamble, 0x1a, count, ...Array.from({ length: count }, () => 1)]);
    const unpacked = (count: number): Uint8Array =>
        Uint8Array.from([...preamble, ...Array.from({ length: count }, () => [0x18, 0x01]).flat()]);

    it("counts every element against max_count 4, packed or not", () => {
        for (const form of [packed, unpacked]) {
            expect(decode_get_object_status_response(form(4))?.supported_formats).toStrictEqual([1, 1, 1, 1]);
            expect(decode_get_object_status_response(form(5))).toBeNull();
        }
        // Split across runs, the bound is on the total.
        expect(decode_get_object_status_response(Uint8Array.from([...packed(3), 0x18, 0x01, 0x18, 0x01]))).toBeNull();
    });

    it("refuses a packed element that is malformed or wider than 32 bits", () => {
        expect(decode_get_object_status_response(Uint8Array.from([...preamble, 0x1a, 0x01, 0x80]))).toBeNull();
        expect(decode_get_object_status_response(Uint8Array.from([...preamble, 0x1a, 0x05, 0x80, 0x80, 0x80, 0x80, 0x10]))).toBeNull();
        expect(decode_get_object_status_response(Uint8Array.from([...preamble, 0x18, 0x80, 0x80, 0x80, 0x80, 0x10]))).toBeNull();
        expect(decode_get_object_status_response(Uint8Array.from([...preamble, 0x1a, 0x05, 0xff, 0xff, 0xff, 0xff, 0x0f]))?.supported_formats)
            .toStrictEqual([0xffffffff]);
    });
});

describe("the object transfer's encoders refuse what no Console may send", () => {
    const id = new Uint8Array(BOUNDS.TRANSACTION_ID).fill(0x10);
    const sha = new Uint8Array(BOUNDS.SHA256).fill(0x92);

    it("refuses an empty chunk and one over the cap, and writes one at the cap", () => {
        expect(() => encode_write_object_chunk_request({ transaction_id: id, offset: 0, data: new Uint8Array(0) })).toThrow(RangeError);
        expect(() => encode_write_object_chunk_request({ transaction_id: id, offset: 0, data: new Uint8Array(1025) })).toThrow(RangeError);
        const full = encode_write_object_chunk_request({ transaction_id: id, offset: 0, data: new Uint8Array(1024) });
        expect(decode_write_object_chunk_request(full)?.data.length).toBe(1024);
    });

    it("refuses an integer outside its field", () => {
        expect(() => encode_write_object_chunk_request({ transaction_id: id, offset: -1, data: Uint8Array.of(1) })).toThrow(RangeError);
        expect(() => encode_commit_object_transfer_request({ transaction_id: id, sha256: sha, encoded_size: 2 ** 53 })).toThrow(RangeError);
        expect(() => encode_identify_gauge_request({ duration_ms: 1.5 })).toThrow(RangeError);
    });

    it("clamps an identification to 30 s, and ends it at 0", () => {
        expect(clamp_identify_duration(60000)).toBe(30000);
        expect(clamp_identify_duration(5000)).toBe(5000);
        expect(clamp_identify_duration(0)).toBe(0);
        expect(clamp_identify_duration(-5)).toBe(0);
    });
});
