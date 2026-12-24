// Host fuzzing of the Console's record parser and every G2 bounded payload.
//
// `docs/17-mvp-usb-protocol.md`: "Malformed input must fail closed without reset, leak,
// active-configuration mutation, or unbounded allocation." The Console is the other endpoint,
// so the same requirement applies to it — a renderer that throws on a corrupt byte has turned
// a noisy cable into a crashed application, and one that grows a buffer from a declared
// length has a different problem again.
//
// The corpus is deliberately hostile: uniform noise, bit flips and truncations of the
// committed vectors, streams that never delimit, COBS blocks whose code bytes lie, and
// protobuf payloads whose lengths lie. A fuzzer that only feeds valid input is theatre, so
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
import { MAX_COBS_RECORD_SIZE, MIN_DECODED_RECORD_SIZE } from "./usb_constants";
import { RECORD_ERROR, RecordReader, validate_record } from "./framing";
import {
    decode_begin_provision_request,
    decode_commit_provision_request,
    decode_get_status_response,
    decode_hello_request,
    decode_hello_response,
    decode_response_preamble,
    decode_subscribe_telemetry_request,
    decode_telemetry_event,
    decode_write_provision_chunk_request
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

describe("the bounded payload decoders under random bytes", () => {
    it("never throws and never reports a field over its bound", () => {
        const random = new Random(0xa5a5c0ff);
        let decoded_ok = 0;

        for (let iteration = 0; iteration < 20000; iteration += 1) {
            const payload = new Uint8Array(random.below(300));
            for (let index = 0; index < payload.length; index += 1) {
                payload[index] = random.byte();
            }

            switch (random.below(9)) {
                case 0: {
                    const message = decode_hello_request(payload);
                    if (message !== null) {
                        decoded_ok += 1;
                        expect(message.console_version.length).toBeLessThanOrEqual(
                            BOUNDS.VERSION_STRING
                        );
                    }
                    break;
                }
                case 1: {
                    const message = decode_hello_response(payload);
                    if (message !== null) {
                        decoded_ok += 1;
                        expect(message.device_id.length).toBeLessThanOrEqual(BOUNDS.DEVICE_ID);
                        expect(message.factory_wifi_mac.length).toBeLessThanOrEqual(
                            BOUNDS.MAC_ADDRESS
                        );
                        expect(message.status.human_detail.length).toBeLessThanOrEqual(
                            BOUNDS.HUMAN_DETAIL
                        );
                    }
                    break;
                }
                case 2: {
                    const message = decode_get_status_response(payload);
                    if (message !== null) {
                        decoded_ok += 1;
                        expect(
                            message.report?.dictionary_sha256.length ?? 0
                        ).toBeLessThanOrEqual(BOUNDS.SHA256);
                    }
                    break;
                }
                case 3: {
                    const message = decode_begin_provision_request(payload);
                    if (message !== null) {
                        decoded_ok += 1;
                        expect(message.transaction_id.length).toBeLessThanOrEqual(
                            BOUNDS.TRANSACTION_ID
                        );
                        expect(message.manifest?.sha256.length ?? 0).toBeLessThanOrEqual(
                            BOUNDS.SHA256
                        );
                    }
                    break;
                }
                case 4: {
                    const message = decode_write_provision_chunk_request(payload);
                    if (message !== null) {
                        decoded_ok += 1;
                        expect(message.data.length).toBeLessThanOrEqual(BOUNDS.CHUNK_DATA);
                    }
                    break;
                }
                case 5: {
                    const message = decode_commit_provision_request(payload);
                    if (message !== null) {
                        decoded_ok += 1;
                        expect(message.sha256.length).toBeLessThanOrEqual(BOUNDS.SHA256);
                    }
                    break;
                }
                case 6: {
                    const message = decode_subscribe_telemetry_request(payload);
                    if (message !== null) {
                        decoded_ok += 1;
                        expect(
                            message.expected_dictionary_sha256.length
                        ).toBeLessThanOrEqual(BOUNDS.SHA256);
                    }
                    break;
                }
                case 7: {
                    const message = decode_telemetry_event(payload);
                    if (message !== null) {
                        decoded_ok += 1;
                        expect(message.signals.length).toBeLessThanOrEqual(
                            BOUNDS.TELEMETRY_SIGNALS
                        );
                        expect(message.ages.length).toBeLessThanOrEqual(
                            BOUNDS.ACQUISITION_GROUPS
                        );
                    }
                    break;
                }
                default: {
                    const message = decode_response_preamble(payload);
                    if (message !== null) {
                        decoded_ok += 1;
                        expect(message.human_detail.length).toBeLessThanOrEqual(
                            BOUNDS.HUMAN_DETAIL
                        );
                    }
                    break;
                }
            }
        }

        // Random bytes are mostly rejected, which is correct; a handful decode because short
        // random inputs are occasionally valid protobuf. If none ever did, this would be
        // measuring the rejection path only.
        expect(decoded_ok).toBeGreaterThan(0);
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
            if (string_field(step, "op") === "request" && string_field(step, "origin") === "local_usb") {
                seen.add(string_field(field_of(step, "expect"), "response_hex"));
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
