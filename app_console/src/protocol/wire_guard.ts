// The checks the generated protobuf decoder does not make.
//
// `generated/usb.ts` and `generated/control.ts` come from ts-proto and decode a
// well-formed message correctly. They are not, on their own, this protocol's decoder,
// because the protobuf specification permits three things that `17-mvp-usb-protocol.md`
// refuses:
//
//   1. A known field carrying the wrong wire type is *skipped* rather than refused.
//      D-053 says a receiver ignores fields it does not know, not fields it knows and
//      cannot read. The rejected corpus pins this as `wrong_wire_type_for_known_field`.
//   2. A length is a length. Nothing generated cares that `human_detail` is bounded at
//      96 characters or that `signals` holds at most 16. nanopb enforces both on the
//      firmware from `schema/*.options`; without this file the two endpoints would
//      accept different messages, which is the one thing a frozen wire format may not
//      allow.
//   3. A varint may be any length and an integer any width. The corpus refuses an
//      eleven-byte varint, a tenth byte carrying bits above the 64th, and a value
//      outside a `uint32` field's domain.
//
// So a payload is walked here *before* it is decoded. The walk is a pure scan: it
// allocates nothing but its own cursor, never partially applies a message, and answers
// only yes or no. Decoding a payload this walk rejected is the bug this module exists
// to make impossible, so every decoder in `messages.ts` calls `accepts()` first.
//
// The tables come from `generated/descriptors.ts`, which is generated from the same
// `.proto` and `.options` that produce the firmware's bounds. They are not written by
// hand and must not be edited here.

import { MESSAGES, spec_of } from "./generated/descriptors";
import type { FieldSpec, MessageSpec } from "./generated/descriptors";

/** Protobuf wire types. Types 3 and 4 are the deprecated groups and are never legal. */
export const WIRE_TYPE = {
    VARINT: 0,
    FIXED64: 1,
    LENGTH: 2,
    FIXED32: 5
} as const;

export type WireTypeValue = (typeof WIRE_TYPE)[keyof typeof WIRE_TYPE];

/** No 64-bit value needs more than ten bytes, so an eleventh is malformed. */
const MAX_VARINT_BYTES = 10;

/** The tenth byte of a varint may only carry the 64th bit; 0x00 or 0x01, nothing else. */
const MAX_TENTH_BYTE = 0x01;

/** A `uint32` field may not carry a value that does not fit in 32 bits. */
const MAX_UINT32 = 0xffffffff;

/** How deep a message may nest before the walk gives up rather than recursing forever. */
const MAX_DEPTH = 8;

/**
 * How wide a varint field's domain is. The generator gives `bits` for a singular field only; a
 * repeated scalar is read as 32 bits, which every one in the frozen schemas is (D-094's
 * `supported_formats`, a `uint32`). A repeated 64-bit scalar would need the generator to say so.
 */
const element_bits = (field: FieldSpec): 32 | 64 | undefined =>
    field.bits ?? (field.shape === "repeated" ? 32 : undefined);

class Cursor {
    readonly #data: Uint8Array;
    #offset: number;
    readonly #end: number;

    constructor(data: Uint8Array, offset: number, end: number) {
        this.#data = data;
        this.#offset = offset;
        this.#end = end;
    }

    get exhausted(): boolean {
        return this.#offset >= this.#end;
    }

    get offset(): number {
        return this.#offset;
    }

    /**
     * Read a varint, or null. Null covers every malformed case at once: a continuation
     * bit at the end of the buffer, more than ten bytes, and a tenth byte carrying bits
     * that cannot be represented.
     */
    read_varint(): number | null {
        let value = 0;
        let shift = 0;
        let bytes = 0;

        for (;;) {
            if (this.#offset >= this.#end) {
                return null;
            }
            const byte = this.#data[this.#offset] as number;
            this.#offset += 1;
            bytes += 1;

            if (bytes === MAX_VARINT_BYTES && (byte & 0x7f) > MAX_TENTH_BYTE) {
                return null;
            }

            // Accumulate in floating point past 32 bits: a JavaScript bitwise OR is a
            // 32-bit operation and would silently discard the high half.
            value += (byte & 0x7f) * Math.pow(2, shift);
            if ((byte & 0x80) === 0) {
                return value;
            }
            if (bytes >= MAX_VARINT_BYTES) {
                return null;
            }
            shift += 7;
        }
    }

    /** Advance over `count` bytes, or fail when they run past the end. */
    skip(count: number): boolean {
        if (count < 0 || this.#offset + count > this.#end) {
            return false;
        }
        this.#offset += count;
        return true;
    }

    /** A cursor over the next `count` bytes, without copying them. */
    sub(count: number): Cursor | null {
        if (count < 0 || this.#offset + count > this.#end) {
            return null;
        }
        const nested = new Cursor(this.#data, this.#offset, this.#offset + count);
        this.#offset += count;
        return nested;
    }
}

/** Why a payload was refused. The text goes into a log, never onto the wire. */
export interface WireRefusal {
    readonly field: string;
    readonly reason: string;
}

const refuse = (field: string, reason: string): WireRefusal => ({ field, reason });

/**
 * Walk one message against its specification.
 *
 * Returns null when the message is acceptable, or the first refusal. First, not all of
 * them: a receiver stops at the first thing it cannot read, and reporting the first is
 * what makes the corpus's "rejected for the stated reason" assertion meaningful.
 */
const walk = (
    cursor: Cursor,
    spec: MessageSpec,
    message_name: string,
    depth: number
): WireRefusal | null => {
    if (depth > MAX_DEPTH) {
        return refuse(message_name, `nested deeper than ${String(MAX_DEPTH)} messages`);
    }

    // Repeated fields are counted across the whole message, because a sender may split
    // them into several runs and the bound is on the total.
    const counts = new Map<number, number>();

    while (!cursor.exhausted) {
        const key = cursor.read_varint();
        if (key === null) {
            return refuse(message_name, "a field key is not a well-formed varint");
        }

        const field_number = Math.floor(key / 8);
        const wire_type = key % 8;

        if (field_number === 0) {
            return refuse(message_name, "field number 0 does not exist");
        }

        const field: FieldSpec | undefined = spec[field_number];

        // An unknown field is skipped, whatever its wire type: that is what lets a newer
        // minor add one (D-053). A known field is held to its declared wire type.
        if (field !== undefined && !field.wire_types.includes(wire_type)) {
            return refuse(
                `${message_name}.${field.name}`,
                `arrived as wire type ${String(wire_type)}, which this field never uses`
            );
        }

        const path = field === undefined
            ? `${message_name}.${String(field_number)}`
            : `${message_name}.${field.name}`;

        switch (wire_type) {
            case WIRE_TYPE.VARINT: {
                const value = cursor.read_varint();
                if (value === null) {
                    return refuse(path, "is not a well-formed varint");
                }
                // A 32-bit field may not carry a value that does not fit in 32 bits; a
                // 64-bit one is already bounded by the ten-byte varint rule above. Only a
                // declared field is checked: an unknown one belongs to a minor this build
                // does not implement, and its width is not ours to assume.
                if (field !== undefined && element_bits(field) === 32 && value > MAX_UINT32) {
                    return refuse(path, "carries a value outside the field's domain");
                }
                // An unpacked repeated scalar is one record per element, and the bound is on
                // the elements.
                if (field !== undefined && field.shape === "repeated") {
                    const seen = (counts.get(field_number) ?? 0) + 1;
                    counts.set(field_number, seen);
                    if (field.bound !== undefined && seen > field.bound) {
                        return refuse(path, `carries more than the ${String(field.bound)} entries the schema allows`);
                    }
                }
                break;
            }
            case WIRE_TYPE.FIXED64: {
                if (!cursor.skip(8)) {
                    return refuse(path, "claims eight bytes that run past the end");
                }
                break;
            }
            case WIRE_TYPE.FIXED32: {
                if (!cursor.skip(4)) {
                    return refuse(path, "claims four bytes that run past the end");
                }
                break;
            }
            case WIRE_TYPE.LENGTH: {
                const length = cursor.read_varint();
                if (length === null) {
                    return refuse(path, "has a length that is not a well-formed varint");
                }
                const nested = cursor.sub(length);
                if (nested === null) {
                    return refuse(
                        path,
                        `claims ${String(length)} bytes that run past the end`
                    );
                }
                if (field === undefined) {
                    break;
                }

                if (field.shape === "repeated" && field.message === undefined) {
                    // A packed run of scalars: every element counts against the bound, and each
                    // must be a well-formed varint within the field's domain.
                    let seen = counts.get(field_number) ?? 0;
                    while (!nested.exhausted) {
                        const element = nested.read_varint();
                        if (element === null) {
                            return refuse(path, "packs an element that is not a well-formed varint");
                        }
                        if (element_bits(field) === 32 && element > MAX_UINT32) {
                            return refuse(path, "packs a value outside the field's domain");
                        }
                        seen += 1;
                    }
                    counts.set(field_number, seen);
                    if (field.bound !== undefined && seen > field.bound) {
                        return refuse(
                            path,
                            `carries more than the ${String(field.bound)} entries the schema allows`
                        );
                    }
                } else if (field.shape === "repeated") {
                    const seen = (counts.get(field_number) ?? 0) + 1;
                    counts.set(field_number, seen);
                    if (field.bound !== undefined && seen > field.bound) {
                        return refuse(
                            path,
                            `carries more than the ${String(field.bound)} entries the schema allows`
                        );
                    }
                } else if (field.bound !== undefined && length > field.bound) {
                    // A string's bound counts characters and a bytes field's counts
                    // bytes. Every string in this schema is ASCII by specification, so
                    // the byte length is the character count; a multi-byte sequence can
                    // only make this stricter, never looser, which is the safe direction.
                    const unit = field.shape === "string" ? "characters" : "bytes";
                    return refuse(
                        path,
                        `is longer than the ${String(field.bound)} ${unit} the schema allows`
                    );
                }

                if (field.message !== undefined) {
                    const inner = MESSAGES[field.message];
                    if (inner === undefined) {
                        return refuse(path, `has no generated descriptor for ${field.message}`);
                    }
                    const trouble = walk(nested, inner, field.message, depth + 1);
                    if (trouble !== null) {
                        return trouble;
                    }
                }
                break;
            }
            default:
                // Wire types 3 and 4 are the deprecated start/end group pair, and 6 and 7
                // have never existed. None of them can be skipped safely.
                return refuse(path, `uses wire type ${String(wire_type)}, which is not legal`);
        }
    }

    return null;
};

/**
 * Check a payload against the named message before decoding it.
 *
 * `message` is a fully qualified name such as `obduck.usb.HelloResponse`. An unknown
 * name throws rather than passing, because a message with no descriptor would otherwise
 * be accepted without any check at all.
 */
export const inspect = (data: Uint8Array, message: string): WireRefusal | null => {
    return walk(new Cursor(data, 0, data.length), spec_of(message), message, 0);
};

/** `inspect()` as a predicate, for the decoders that only need yes or no. */
export const accepts = (data: Uint8Array, message: string): boolean => {
    return inspect(data, message) === null;
};
