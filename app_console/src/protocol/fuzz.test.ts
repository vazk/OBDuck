// Host fuzzing of the Console's record parser and every G2 bounded payload.
//
// `docs/17-mvp-usb-protocol.md`: "Malformed input must fail closed without reset, leak,
// active-configuration mutation, or unbounded allocation." The Console is the other endpoint,
// so the same requirement applies to it — a renderer that throws on a corrupt byte has turned
// a noisy cable into a crashed application, and one that grows a buffer from a declared
// length has a different problem again.
//
// The corpus is deliberately hostile: uniform noise, bit flips and truncations of the
// committed vectors, streams that never delimit, COBS blocks whose code bytes lie, protobuf
// payloads whose lengths lie, and well-formed ones whose fields sit at a bound, one past it, or
// at the edge of an integer's domain. A fuzzer that only feeds valid input is theatre, so
// the tests below also assert that the generator actually produces both outcomes.

import { describe, expect, it } from "vitest";

import {
    as_array,
    bytes_from_hex,
    field_of,
    has_field,
    hex_field,
    load_vector,
    string_field
} from "./vector_corpus";
import { CommandDecodeError, decode_execute_command_response } from "./commands";
import type { ExecuteCommandResponse } from "./commands";
import { MAX_COBS_RECORD_SIZE, MAX_PAYLOAD_SIZE, MIN_DECODED_RECORD_SIZE } from "./usb_constants";
import { RECORD_ERROR, RecordReader, validate_record } from "./framing";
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
    decode_write_provision_chunk_response
} from "./messages";
import { BOUNDS } from "./usb_constants";
import { UsbClient } from "./usb_client";

/** xorshift-style PRNG, so a failure reproduces from its seed rather than from "it happened
 * once". Deliberately not Math.random. */
class Random {
    private state: number;

    constructor(seed: number) {
        this.state = seed === 0 ? 0x9e3779b9 : seed >>> 0;
    }

    next(): number {
        let value = this.state;
        value ^= value << 13;
        value >>>= 0;
        value ^= value >>> 17;
        value ^= value << 5;
        value >>>= 0;
        this.state = value;
        return value;
    }

    below(bound: number): number {
        return this.next() % bound;
    }

    byte(): number {
        return this.next() & 0xff;
    }
}

const seed_corpus = (): Uint8Array[] => {
    const corpus: Uint8Array[] = [];
    corpus.push(hex_field(field_of(load_vector("usb_framing_v1.json"), "vector"),
        "cobs_wire_record_hex"));
    for (const entry of as_array(field_of(load_vector("usb_framing_cases_v1.json"), "cases"))) {
        corpus.push(hex_field(entry, "cobs_wire_record_hex"));
    }
    for (const entry of as_array(
        field_of(load_vector("usb_framing_failures_v1.json"), "cases")
    )) {
        if (has_field(entry, "wire_stream_hex")) {
            corpus.push(hex_field(entry, "wire_stream_hex"));
        }
    }
    return corpus;
};

const mutate = (input: Uint8Array, random: Random): Uint8Array => {
    const kind = random.below(9);
    if (kind === 0) {
        const output = Uint8Array.from(input);
        const flips = 1 + random.below(8);
        for (let index = 0; index < flips && output.length > 0; index += 1) {
            const position = random.below(output.length);
            output[position] = (output[position] ?? 0) ^ (1 << random.below(8));
        }
        return output;
    }
    if (kind === 1) {
        return input.subarray(0, input.length === 0 ? 0 : random.below(input.length));
    }
    if (kind === 2) {
        // A delimiter in the middle, splitting one record into two partial ones.
        const position = input.length === 0 ? 0 : random.below(input.length);
        const output = new Uint8Array(input.length + 1);
        output.set(input.subarray(0, position), 0);
        output[position] = 0x00;
        output.set(input.subarray(position), position + 1);
        return output;
    }
    if (kind === 3) {
        return Uint8Array.from(Array.from(input).filter((value) => value !== 0));
    }
    if (kind === 4) {
        const output = Uint8Array.from(input);
        if (output.length > 0) {
            output[0] = 1 + random.below(255);
        }
        return output;
    }
    if (kind === 5) {
        const extra = random.below(64);
        const output = new Uint8Array(input.length + extra);
        output.set(input, 0);
        for (let index = 0; index < extra; index += 1) {
            output[input.length + index] = random.byte();
        }
        return output;
    }
    if (kind === 6) {
        return input.subarray(input.length < 4 ? 0 : random.below(input.length));
    }
    if (kind === 7) {
        // Longer than any legal record, with no delimiter at all.
        return new Uint8Array(MAX_COBS_RECORD_SIZE + 1 + random.below(512)).fill(0xff);
    }
    const output = new Uint8Array(random.below(4200));
    for (let index = 0; index < output.length; index += 1) {
        output[index] = random.byte();
    }
    return output;
};

describe("the record parser under hostile input", () => {
    it("survives 20 000 mutated streams with bounded buffers and no throw", () => {
        const corpus = seed_corpus();
        expect(corpus.length).toBeGreaterThan(5);

        const random = new Random(0x0bd0c123);
        const reader = new RecordReader();
        const buffer_bytes = reader.buffer_bytes;
        let accepted = 0;
        let discarded = 0;

        for (let iteration = 0; iteration < 20000; iteration += 1) {
            const seed = corpus[random.below(corpus.length)] ?? new Uint8Array(0);
            const stream = mutate(seed, random);
            for (const outcome of reader.push_chunk(stream)) {
                if (outcome.status === "record") {
                    accepted += 1;
                    // Anything accepted must still pass validation when checked again, and
                    // its declared payload length must be the bytes actually present.
                    expect(validate_record(outcome.record).error).toBe(RECORD_ERROR.NONE);
                    expect(outcome.validation.payload.length).toBe(
                        outcome.record.length - MIN_DECODED_RECORD_SIZE
                    );
                } else {
                    discarded += 1;
                }
            }
        }

        expect(reader.buffer_bytes).toBe(buffer_bytes);
        expect(reader.high_water).toBeLessThanOrEqual(MAX_COBS_RECORD_SIZE);
        // The generator must actually exercise both paths. A fuzzer that only ever produces
        // rejections is not testing the accept path, and vice versa.
        expect(accepted).toBeGreaterThan(10);
        expect(discarded).toBeGreaterThan(1000);
    });

    it("still parses a known-good record after every kind of garbage", () => {
        const good = hex_field(field_of(load_vector("usb_framing_v1.json"), "vector"),
            "cobs_wire_record_hex");
        const corpus = seed_corpus();
        const random = new Random(0xfeedface);
        const reader = new RecordReader();

        for (let iteration = 0; iteration < 3000; iteration += 1) {
            const seed = corpus[random.below(corpus.length)] ?? new Uint8Array(0);
            reader.push_chunk(mutate(seed, random));

            let recovered = reader
                .push_chunk(good)
                .some((outcome) => outcome.status === "record");
            if (!recovered) {
                // Garbage that did not end in a delimiter leaves a partial block in front of
                // the good record, so one extra delimiter is all the recovery that can be
                // required of a receiver.
                reader.push_chunk(new Uint8Array([0x00]));
                recovered = reader
                    .push_chunk(good)
                    .some((outcome) => outcome.status === "record");
            }
            expect(recovered, `iteration ${iteration}`).toBe(true);
        }
    });
});

describe("the client under hostile input", () => {
    it("never delivers a response nobody asked for and never throws", () => {
        const client = new UsbClient();
        const corpus = seed_corpus();
        const random = new Random(0xdeadbeef);
        let responses = 0;

        for (let iteration = 0; iteration < 5000; iteration += 1) {
            const seed = corpus[random.below(corpus.length)] ?? new Uint8Array(0);
            for (const arrival of client.consume(mutate(seed, random))) {
                if (arrival.kind === "response") {
                    responses += 1;
                }
            }
        }

        // Nothing was ever requested, so nothing can legitimately be a response. Everything
        // the fuzzer produced was either discarded or reported as a version mismatch.
        expect(responses).toBe(0);
        expect(client.hello_completed).toBe(false);
        expect(client.telemetry.received_total).toBe(0);
    });
});

// --- ExecuteCommandResponse -----------------------------------------------------

/** Every distinct local-USB answer in wire-format class 9: refusals with and without a
 * result, and GetStatus answers with a report. */
const command_response_corpus = (): Uint8Array[] => {
    const seen = new Set<string>();
    for (const scenario of as_array(field_of(load_vector("command_authority_v1.json"), "scenarios"))) {
        for (const step of as_array(field_of(scenario, "steps"))) {
            if (string_field(step, "op") !== "request" || string_field(step, "origin") !== "local_usb") {
                continue;
            }
            // A step that accepts either the recorded or a fresh answer lists both under one_of.
            const expect = field_of(step, "expect");
            const either = typeof expect === "object" && expect !== null && !Array.isArray(expect) &&
                "one_of" in expect;
            const answers = either ? as_array(field_of(expect, "one_of")) : [expect];
            for (const answer of answers) {
                seen.add(string_field(answer, "response_hex"));
            }
        }
    }
    return [...seen].map(bytes_from_hex);
};

/** Protobuf-shaped damage: lying lengths and keys, not just noise. */
const mutate_payload = (input: Uint8Array, other: Uint8Array, random: Random): Uint8Array => {
    const output = Array.from(input);
    const position = output.length === 0 ? 0 : random.below(output.length);
    switch (random.below(8)) {
        case 0:
            for (let flips = 1 + random.below(4); flips > 0 && output.length > 0; flips -= 1) {
                const index = random.below(output.length);
                output[index] = (output[index] ?? 0) ^ (1 << random.below(8));
            }
            break;
        case 1:
            output.length = position;
            break;
        case 2:
            output.splice(position, 0, random.byte());
            break;
        case 3:
            output.splice(position, 1 + random.below(3));
            break;
        case 4:
            // A length or a key replaced outright, often with one that claims too much.
            output[position] = random.below(2) === 0 ? random.byte() : 0x7f;
            break;
        case 5:
            output.push(...Array.from(other.subarray(random.below(other.length + 1))));
            break;
        case 6:
            output.splice(position, 0, ...Array.from(input.subarray(0, random.below(input.length + 1))));
            break;
        default:
            // A long varint, or one whose tenth byte runs past 64 bits.
            output.splice(position, 0, ...new Array<number>(1 + random.below(10)).fill(0xff), random.byte());
            break;
    }
    return Uint8Array.from(output);
};

const MAX_UINT32 = 0xffffffff;

const is_uint32 = (value: number): boolean => Number.isInteger(value) && value >= 0 && value <= MAX_UINT32;

/** The first bound a decoded answer breaks, or null. */
const bound_broken = (response: ExecuteCommandResponse): string | null => {
    const { status, result, report } = response;
    if (!is_uint32(status.status) || !is_uint32(status.detail_code)) {
        return "status";
    }
    if (status.human_detail.length > BOUNDS.HUMAN_DETAIL) {
        return "status.human_detail";
    }
    if (result !== null) {
        if (![result.request_id, result.status, result.detail_code, result.state_revision].every(is_uint32)) {
            return "result integers";
        }
        if (result.human_detail.length > BOUNDS.HUMAN_DETAIL) {
            return "result.human_detail";
        }
    }
    if (report !== null) {
        if (report.project_id.length > BOUNDS.PROJECT_ID || report.hub_device_id.length > BOUNDS.DEVICE_ID ||
            report.boot_nonce.length > BOUNDS.BOOT_NONCE || report.dictionary_sha256.length > BOUNDS.SHA256) {
            return "report bytes";
        }
        if (report.fw_version.length > BOUNDS.VERSION_STRING) {
            return "report.fw_version";
        }
        if (![report.project_revision, report.state_revision, report.can_mode, report.last_error]
            .every(is_uint32)) {
            return "report integers";
        }
        if (!Number.isSafeInteger(report.uptime_us) || report.uptime_us < 0) {
            return "report.uptime_us";
        }
    }
    return null;
};

describe("the ExecuteCommandResponse decoder under mutation", () => {
    it("returns an answer within every bound or throws its typed error, and nothing else", () => {
        const corpus = command_response_corpus();
        expect(corpus.length).toBeGreaterThan(10);

        const random = new Random(0xc0dec0de);
        let decoded = 0;
        let refused = 0;
        const failures: string[] = [];

        for (let iteration = 0; iteration < 40000; iteration += 1) {
            const seed = corpus[random.below(corpus.length)] ?? new Uint8Array(0);
            const other = corpus[random.below(corpus.length)] ?? new Uint8Array(0);
            let payload = mutate_payload(seed, other, random);
            if (random.below(4) === 0) {
                payload = mutate_payload(payload, other, random);
            }
            try {
                const broken = bound_broken(decode_execute_command_response(payload));
                decoded += 1;
                if (broken !== null && failures.length < 5) {
                    failures.push(`iteration ${String(iteration)}: ${broken} over its bound`);
                }
            } catch (error) {
                if (error instanceof CommandDecodeError) {
                    refused += 1;
                } else if (failures.length < 5) {
                    failures.push(`iteration ${String(iteration)}: threw ${String(error)}`);
                }
            }
        }

        expect(failures).toStrictEqual([]);
        // Both outcomes, or the loop measured only one path.
        expect(decoded).toBeGreaterThan(1000);
        expect(refused).toBeGreaterThan(1000);
    });
});

// --- every G2 payload ------------------------------------------------------------

/** One decoder from `messages.ts`. A null return is its refusal; it has no other. */
interface PayloadDecoder {
    message: string;
    decode: (data: Uint8Array) => object | null;
}

const PAYLOAD_DECODERS: readonly PayloadDecoder[] = [
    { message: "obduck.usb.ResponsePreamble", decode: decode_response_preamble },
    { message: "obduck.usb.HelloRequest", decode: decode_hello_request },
    { message: "obduck.usb.HelloResponse", decode: decode_hello_response },
    { message: "obduck.usb.GetStatusRequest", decode: (data) => (decode_get_status_request(data) ? {} : null) },
    { message: "obduck.usb.GetStatusResponse", decode: decode_get_status_response },
    { message: "obduck.usb.BeginProvisionRequest", decode: decode_begin_provision_request },
    { message: "obduck.usb.BeginProvisionResponse", decode: decode_begin_provision_response },
    { message: "obduck.usb.WriteProvisionChunkRequest", decode: decode_write_provision_chunk_request },
    { message: "obduck.usb.WriteProvisionChunkResponse", decode: decode_write_provision_chunk_response },
    { message: "obduck.usb.GetProvisionStatusRequest", decode: decode_get_provision_status_request },
    { message: "obduck.usb.GetProvisionStatusResponse", decode: decode_get_provision_status_response },
    { message: "obduck.usb.CommitProvisionRequest", decode: decode_commit_provision_request },
    { message: "obduck.usb.CommitProvisionResponse", decode: decode_commit_provision_response },
    { message: "obduck.usb.AbortProvisionRequest", decode: decode_abort_provision_request },
    { message: "obduck.usb.AbortProvisionResponse", decode: decode_abort_provision_response },
    { message: "obduck.usb.SubscribeTelemetryRequest", decode: decode_subscribe_telemetry_request },
    { message: "obduck.usb.SubscribeTelemetryResponse", decode: decode_subscribe_telemetry_response },
    { message: "obduck.usb.UnsubscribeTelemetryResponse", decode: decode_unsubscribe_telemetry_response },
    { message: "obduck.usb.TelemetryEvent", decode: decode_telemetry_event }
];

/** Every payload in `usb_messages_v1.json`, accepted or not, grouped by the message it names. */
const payload_corpus = (): Map<string, Uint8Array[]> => {
    const file = load_vector("usb_messages_v1.json");
    const corpus = new Map<string, Uint8Array[]>();
    for (const group of ["cases", "tolerated", "rejected"]) {
        for (const entry of as_array(field_of(file, group))) {
            const message = string_field(entry, "message");
            corpus.set(message, [...(corpus.get(message) ?? []), hex_field(entry, "encoded_hex")]);
        }
    }
    return corpus;
};

/** One field, its value kept as bytes: a varint's encoding, a fixed field's bytes, or a
 * length-delimited field's contents without the length. */
interface WireField {
    number: number;
    wire_type: number;
    value: Uint8Array;
}

/** A varint and the offset after it, or null. Accumulates in floating point past 32 bits. */
const read_varint = (data: Uint8Array, offset: number): [number, number] | null => {
    let value = 0;
    let scale = 1;
    for (let index = offset; index < data.length && index < offset + 10; index += 1) {
        const byte = data[index] as number;
        value += (byte & 0x7f) * scale;
        if ((byte & 0x80) === 0) {
            return [value, index + 1];
        }
        scale *= 0x80;
    }
    return null;
};

const write_varint = (value: number): number[] => {
    const bytes: number[] = [];
    let rest = value;
    while (rest >= 0x80) {
        bytes.push((rest % 0x80) | 0x80);
        rest = Math.floor(rest / 0x80);
    }
    bytes.push(rest);
    return bytes;
};

/** The fields of a well-formed message, or null when it is not one. */
const parse_fields = (data: Uint8Array): WireField[] | null => {
    const fields: WireField[] = [];
    let offset = 0;
    while (offset < data.length) {
        const key = read_varint(data, offset);
        if (key === null) {
            return null;
        }
        const wire_type = key[0] % 8;
        let start = key[1];
        let end: number;
        if (wire_type === 0) {
            const value = read_varint(data, start);
            if (value === null) {
                return null;
            }
            end = value[1];
        } else if (wire_type === 1 || wire_type === 5) {
            end = start + (wire_type === 1 ? 8 : 4);
        } else if (wire_type === 2) {
            const length = read_varint(data, start);
            if (length === null) {
                return null;
            }
            start = length[1];
            end = start + length[0];
        } else {
            return null;
        }
        if (end > data.length) {
            return null;
        }
        fields.push({ number: Math.floor(key[0] / 8), wire_type, value: data.subarray(start, end) });
        offset = end;
    }
    return fields;
};

const serialise = (fields: WireField[]): Uint8Array => {
    const output: number[] = [];
    for (const field of fields) {
        output.push(...write_varint(field.number * 8 + field.wire_type));
        if (field.wire_type === 2) {
            output.push(...write_varint(field.value.length));
        }
        output.push(...field.value);
    }
    return Uint8Array.from(output);
};

/** Values at the edges of every integer domain in the schema: an enum at and above 2^31, which
 * ts-proto reads as signed, 2^32, outside every 32-bit field, and 2^60, which no JavaScript
 * number holds exactly. */
const EDGE_VALUES = [0, 1, 0x7f, 0x80, 0x7fffffff, 0x80000000, 0xffffffff, 0x100000000,
    Number.MAX_SAFE_INTEGER, 2 ** 60];

/** Every bound in the schema and one past it, up to the payload cap. */
const EDGE_LENGTHS = [0, 1, 6, 7, 16, 17, 24, 25, 32, 33, 96, 97, 1024, 1025, MAX_PAYLOAD_SIZE];

const pick = (values: readonly number[], random: Random): number => values[random.below(values.length)] ?? 0;

const edge_length = (random: Random): number =>
    random.below(4) === 0 ? random.below(MAX_PAYLOAD_SIZE + 1) : pick(EDGE_LENGTHS, random);

const varint_value = (random: Random): Uint8Array => Uint8Array.from(write_varint(pick(EDGE_VALUES, random)));

/** A well-formed field, so the guard reads its value rather than refusing its framing. */
const fresh_field = (random: Random, number: number): WireField => {
    const wire_type = pick([0, 0, 2, 2, 1, 5], random);
    if (wire_type === 0) {
        return { number, wire_type, value: varint_value(random) };
    }
    if (wire_type === 2) {
        return { number, wire_type, value: new Uint8Array(edge_length(random)).fill(0x41) };
    }
    return { number, wire_type, value: new Uint8Array(wire_type === 1 ? 8 : 4).fill(random.byte()) };
};

/** Damage that keeps the message well-formed: a varint at a domain edge, the same damage inside a
 * submessage, a field repeated, dropped or replaced, or a new field. */
const mutate_fields = (fields: WireField[], random: Random, depth: number): WireField[] => {
    const output = [...fields];
    const index = random.below(output.length + 1);
    const field = output[index];
    const kind = random.below(5);
    if (field === undefined || kind === 4) {
        output.splice(index, 0, fresh_field(random, 1 + random.below(14)));
    } else if (kind === 0) {
        output[index] = field.wire_type === 0 ? { ...field, value: varint_value(random) } : fresh_field(random, field.number);
    } else if (kind === 1) {
        const inner = field.wire_type === 2 && depth < 2 ? parse_fields(field.value) : null;
        output[index] = inner === null
            ? fresh_field(random, field.number)
            : { ...field, value: serialise(mutate_fields(inner, random, depth + 1)) };
    } else if (kind === 2) {
        output.splice(index, 0, ...new Array<WireField>(1 + random.below(BOUNDS.TELEMETRY_SIGNALS + 1)).fill(field));
    } else {
        output.splice(index, 1);
    }
    return output;
};

/** Noise up to the payload cap, or one to three rounds of structural and byte-level damage to a
 * committed vector, cut at the cap as the framing would cut it. */
const hostile_payload = (seed: Uint8Array, other: Uint8Array, random: Random): Uint8Array => {
    if (random.below(16) === 0) {
        const noise = new Uint8Array(random.below(2) === 0 ? random.below(300) : random.below(MAX_PAYLOAD_SIZE + 1));
        for (let index = 0; index < noise.length; index += 1) {
            noise[index] = random.byte();
        }
        return noise;
    }
    let payload = seed;
    for (let rounds = 1 + random.below(3); rounds > 0; rounds -= 1) {
        const fields = random.below(3) === 0 ? null : parse_fields(payload);
        payload = fields === null ? mutate_payload(payload, other, random) : serialise(mutate_fields(fields, random, 0));
    }
    return payload.length > MAX_PAYLOAD_SIZE ? payload.subarray(0, MAX_PAYLOAD_SIZE) : payload;
};

/** Each bounded string and bytes field by its `.proto` name, from `usb_constants.ts` rather than
 * from the descriptors the guard reads. */
const LENGTH_BOUNDS: Readonly<Record<string, number>> = {
    human_detail: BOUNDS.HUMAN_DETAIL,
    console_version: BOUNDS.VERSION_STRING,
    firmware_version: BOUNDS.VERSION_STRING,
    fw_version: BOUNDS.VERSION_STRING,
    hardware_revision: BOUNDS.HARDWARE_REVISION,
    target_hardware: BOUNDS.HARDWARE_STRING,
    factory_wifi_mac: BOUNDS.MAC_ADDRESS,
    device_id: BOUNDS.DEVICE_ID,
    hub_device_id: BOUNDS.DEVICE_ID,
    target_device_id: BOUNDS.DEVICE_ID,
    project_id: BOUNDS.PROJECT_ID,
    transaction_id: BOUNDS.TRANSACTION_ID,
    pending_transaction_id: BOUNDS.TRANSACTION_ID,
    boot_nonce: BOUNDS.BOOT_NONCE,
    sha256: BOUNDS.SHA256,
    manifest_sha256: BOUNDS.SHA256,
    dictionary_sha256: BOUNDS.SHA256,
    expected_dictionary_sha256: BOUNDS.SHA256,
    data: BOUNDS.CHUNK_DATA
};

const COUNT_BOUNDS: Readonly<Record<string, number>> = {
    signals: BOUNDS.TELEMETRY_SIGNALS,
    ages: BOUNDS.ACQUISITION_GROUPS
};

/** The `uint64` fields. Every other integer is a `uint32` or an enum, which the guard holds to
 * the same 32 bits. */
const WIDE_INTEGERS = new Set(["monotonic_us", "uptime_us", "encoded_size", "decoded_size_limit", "declared_size"]);

/** The first bound a decoded G2 message breaks, or null. A field these tables do not name is a
 * failure too, so a new field cannot pass unchecked. */
const g2_bound_broken = (value: unknown, path: string, key: string): string | null => {
    if (value === null || typeof value === "boolean") {
        return null;
    }
    if (typeof value === "number") {
        // A telemetry signal's `value` is a float, NaN included.
        if (key === "value") {
            return null;
        }
        const held = WIDE_INTEGERS.has(key) ? Number.isSafeInteger(value) && value >= 0 : is_uint32(value);
        return held ? null : `${path} = ${String(value)}`;
    }
    if (typeof value === "string" || value instanceof Uint8Array) {
        const bound = LENGTH_BOUNDS[key];
        if (bound === undefined) {
            return `${path} has no bound in this test`;
        }
        return value.length <= bound ? null : `${path} is ${String(value.length)} long`;
    }
    if (Array.isArray(value)) {
        const bound = COUNT_BOUNDS[key];
        if (bound === undefined || value.length > bound) {
            return `${path} holds ${String(value.length)}`;
        }
        for (const [index, element] of value.entries()) {
            const broken = g2_bound_broken(element, `${path}[${String(index)}]`, "");
            if (broken !== null) {
                return broken;
            }
        }
        return null;
    }
    if (typeof value === "object") {
        for (const [name, field] of Object.entries(value)) {
            const broken = g2_bound_broken(field, `${path}.${name}`, name);
            if (broken !== null) {
                return broken;
            }
        }
        return null;
    }
    return `${path} is a ${typeof value}`;
};

describe("every G2 payload decoder under mutation of the committed vectors", () => {
    it("returns a message within every bound or null, never throws, and takes both paths", () => {
        const corpus = payload_corpus();
        const everything = [...corpus.values()].flat();
        expect(everything.length).toBeGreaterThan(30);

        const random = new Random(0x62a5eed5);
        const accepted = new Map<string, number>();
        const refused = new Map<string, number>();
        const failures: string[] = [];
        let longest = 0;

        for (let iteration = 0; iteration < 40000; iteration += 1) {
            const decoder = PAYLOAD_DECODERS[random.below(PAYLOAD_DECODERS.length)] as PayloadDecoder;
            const own = corpus.get(decoder.message) ?? [];
            const seeds = own.length > 0 && random.below(4) !== 0 ? own : everything;
            const seed = seeds[random.below(seeds.length)] ?? new Uint8Array(0);
            const other = everything[random.below(everything.length)] ?? new Uint8Array(0);
            const payload = hostile_payload(seed, other, random);
            longest = Math.max(longest, payload.length);
            try {
                const message = decoder.decode(payload);
                const tally = message === null ? refused : accepted;
                tally.set(decoder.message, (tally.get(decoder.message) ?? 0) + 1);
                const broken = message === null ? null : g2_bound_broken(message, decoder.message, "");
                if (broken !== null && failures.length < 5) {
                    failures.push(`iteration ${String(iteration)}: ${broken}`);
                }
            } catch (error) {
                if (failures.length < 5) {
                    failures.push(`iteration ${String(iteration)}: ${decoder.message} threw ${String(error)}`);
                }
            }
        }

        expect(failures).toStrictEqual([]);
        expect(longest).toBe(MAX_PAYLOAD_SIZE);
        // Every decoder took both paths, or the loop measured only one of them for it. Each sees
        // about 2100 payloads; the fewest any accepts is about 260.
        for (const { message } of PAYLOAD_DECODERS) {
            expect(accepted.get(message) ?? 0, `${message} accepted`).toBeGreaterThan(100);
            expect(refused.get(message) ?? 0, `${message} refused`).toBeGreaterThan(100);
        }
    });
});
