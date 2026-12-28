// Host fuzzing of the object transfer's response decoders, 0x0060 to 0x0065 and IdentifyGauge
// (D-094). docs/17 § Step 7b: "Fuzz ... every new payload decoder in both languages." The
// property is `fuzz.test.ts`'s for the G2 payloads: a decoder returns a message within every
// bound of `usb.options`, or null; it never throws; and the loop takes both paths for every
// decoder, or it measured only one.

import { describe, expect, it } from "vitest";

import {
    decode_abort_object_transfer_response,
    decode_begin_object_transfer_response,
    decode_commit_object_transfer_response,
    decode_get_object_status_response,
    decode_get_object_transfer_status_response,
    decode_identify_gauge_response,
    decode_write_object_chunk_response
} from "./object_messages";
import { object_request_steps, OBJECT_SCENARIOS } from "./object_corpus";
import { BOUNDS, MAX_PAYLOAD_SIZE, MESSAGE_TYPE } from "./usb_constants";

/** xorshift, so a failure reproduces from its seed. */
class Random {
    private state: number;

    constructor(seed: number) {
        this.state = seed >>> 0;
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

interface Decoder {
    message_type: number;
    decode(payload: Uint8Array): object | null;
}

const DECODERS: readonly Decoder[] = [
    { message_type: MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, decode: decode_begin_object_transfer_response },
    { message_type: MESSAGE_TYPE.WRITE_OBJECT_CHUNK, decode: decode_write_object_chunk_response },
    { message_type: MESSAGE_TYPE.GET_OBJECT_TRANSFER_STATUS, decode: decode_get_object_transfer_status_response },
    { message_type: MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER, decode: decode_commit_object_transfer_response },
    { message_type: MESSAGE_TYPE.ABORT_OBJECT_TRANSFER, decode: decode_abort_object_transfer_response },
    { message_type: MESSAGE_TYPE.GET_OBJECT_STATUS, decode: decode_get_object_status_response },
    { message_type: MESSAGE_TYPE.IDENTIFY_GAUGE, decode: decode_identify_gauge_response }
];

/** Every answer in the corpus, by message type: OK answers, refusals and human details. */
const seeds = (): Map<number, Uint8Array[]> => {
    const by_type = new Map<number, Uint8Array[]>();
    for (const step of OBJECT_SCENARIOS.flatMap(object_request_steps)) {
        by_type.set(step.message_type, [...(by_type.get(step.message_type) ?? []), step.response]);
    }
    return by_type;
};

const mutate = (input: Uint8Array, other: Uint8Array, random: Random): Uint8Array => {
    const kind = random.below(8);
    const output = Array.from(input);
    if (kind === 0) {
        for (let flips = 1 + random.below(6); flips > 0 && output.length > 0; flips -= 1) {
            const position = random.below(output.length);
            output[position] = (output[position] ?? 0) ^ (1 << random.below(8));
        }
    } else if (kind === 1) {
        output.length = output.length === 0 ? 0 : random.below(output.length);
    } else if (kind === 2) {
        for (let extra = 1 + random.below(40); extra > 0; extra -= 1) {
            output.push(random.byte());
        }
    } else if (kind === 3 && output.length > 0) {
        // A length or a tag that lies: one byte replaced by a value near a boundary.
        const position = random.below(output.length);
        output[position] = [0x00, 0x01, 0x0f, 0x10, 0x11, 0x1f, 0x20, 0x21, 0x7f, 0x80, 0xff][random.below(11)] ?? 0;
    } else if (kind === 4) {
        // Another answer's fields spliced in: a field of the wrong type for this message.
        const cut = output.length === 0 ? 0 : random.below(output.length);
        const from = other.length === 0 ? 0 : random.below(other.length);
        return Uint8Array.from([...output.slice(0, cut), ...Array.from(other.subarray(from))]);
    } else if (kind === 5) {
        // A bytes field one past its bound: field 3 of GetObjectTransferStatusResponse is the
        // transaction id, and field 10 of GetObjectStatusResponse the pending one.
        const field = [0x1a, 0x52, 0x2a, 0x12][random.below(4)] ?? 0x1a;
        const length = [15, 16, 17, 31, 32, 33][random.below(6)] ?? 17;
        output.push(field, length, ...Array.from({ length }, () => random.byte()));
    } else if (kind === 6) {
        // supported_formats past its count of 4, packed or not.
        const count = 3 + random.below(4);
        if (random.below(2) === 0) {
            output.push(0x1a, count, ...Array.from({ length: count }, () => 1));
        } else {
            for (let index = 0; index < count; index += 1) {
                output.push(0x18, 1);
            }
        }
    } else {
        return Uint8Array.from({ length: random.below(random.below(2) === 0 ? 64 : MAX_PAYLOAD_SIZE + 1) }, () => random.byte());
    }
    return Uint8Array.from(output);
};

const is_uint32 = (value: number): boolean => Number.isInteger(value) && value >= 0 && value <= 0xffffffff;

const LENGTH_BOUNDS: Readonly<Record<string, number>> = {
    human_detail: BOUNDS.HUMAN_DETAIL,
    transaction_id: BOUNDS.TRANSACTION_ID,
    pending_transaction_id: BOUNDS.TRANSACTION_ID,
    manifest_sha256: BOUNDS.SHA256,
    active_sha256: BOUNDS.SHA256,
    sha256: BOUNDS.SHA256,
    boot_detail: BOUNDS.BOOT_DETAIL
};

const WIDE = new Set(["declared_size", "encoded_size"]);

/** Repeated fields' counts: usb.options' max_count, which the wire guard enforces. */
const COUNT_BOUNDS: Readonly<Record<string, number>> = {
    supported_formats: BOUNDS.SUPPORTED_FORMATS,
    gauge_styles: 16,
    value_fonts: 32,
    display_units: 32
};

/** The first bound a decoded message breaks, or null. A field these tables do not name fails. */
const bound_broken = (value: unknown, path: string, key: string): string | null => {
    if (value === null || typeof value === "boolean") {
        return null;
    }
    if (typeof value === "number") {
        const held = WIDE.has(key) ? Number.isSafeInteger(value) && value >= 0 : is_uint32(value);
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
        const count = COUNT_BOUNDS[key];
        if (count === undefined || value.length > count) {
            return `${path} holds ${String(value.length)}`;
        }
        return value.every((element) => typeof element === "number" && is_uint32(element)) ? null : `${path} holds a non-uint32`;
    }
    if (typeof value === "object") {
        for (const [name, field] of Object.entries(value)) {
            const broken = bound_broken(field, `${path}.${name}`, name);
            if (broken !== null) {
                return broken;
            }
        }
        return null;
    }
    return `${path} is a ${typeof value}`;
};

describe("the object transfer's response decoders under mutation of the committed answers", () => {
    it("return a message within every bound or null, never throw, and take both paths", () => {
        const corpus = seeds();
        const everything = [...corpus.values()].flat();
        expect(everything.length).toBeGreaterThan(140);
        const random = new Random(0x0b1ec7f5);
        const accepted = new Map<number, number>();
        const refused = new Map<number, number>();
        const failures: string[] = [];

        for (let iteration = 0; iteration < 30000; iteration += 1) {
            const decoder = DECODERS[random.below(DECODERS.length)] as Decoder;
            const own = corpus.get(decoder.message_type) ?? [];
            const seed = (own.length > 0 && random.below(4) !== 0 ? own : everything)[random.below(own.length > 0 ? own.length : everything.length)]
                ?? new Uint8Array(0);
            const other = everything[random.below(everything.length)] ?? new Uint8Array(0);
            let payload = mutate(seed, other, random);
            if (random.below(3) === 0) {
                payload = mutate(payload, other, random);
            }
            if (payload.length > MAX_PAYLOAD_SIZE) {
                payload = payload.subarray(0, MAX_PAYLOAD_SIZE);
            }
            try {
                const message = decoder.decode(payload);
                const tally = message === null ? refused : accepted;
                tally.set(decoder.message_type, (tally.get(decoder.message_type) ?? 0) + 1);
                const broken = message === null ? null : bound_broken(message, `type ${String(decoder.message_type)}`, "");
                if (broken !== null && failures.length < 5) {
                    failures.push(`iteration ${String(iteration)}: ${broken}`);
                }
            } catch (error) {
                if (failures.length < 5) {
                    failures.push(`iteration ${String(iteration)}: type ${String(decoder.message_type)} threw ${String(error)}`);
                }
            }
        }

        expect(failures).toStrictEqual([]);
        for (const { message_type } of DECODERS) {
            expect(accepted.get(message_type) ?? 0, `${String(message_type)} accepted`).toBeGreaterThan(100);
            expect(refused.get(message_type) ?? 0, `${String(message_type)} refused`).toBeGreaterThan(100);
        }
    });
});
