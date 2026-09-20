// A bounded protobuf reader and writer for the MVP USB payloads.
//
// Why this exists rather than generated `ts-proto` code: `versions.json` pins ts-proto but
// records that it is not yet in `app_console`'s dependencies, and its firmware counterpart —
// nanopb — has an integration method that is still an open decision. The record envelope,
// validation ordering, dispatcher authority and backpressure are the substance of gate G2 and
// none of them depend on that packaging question.
//
// What keeps it honest: the wire bytes in `schema/testvectors/usb_messages_v1.json` are
// produced by `protoc --encode`, not by this code. `messages.test.ts` requires every vector
// to decode into the expected fields AND to re-encode to protoc's bytes exactly, so swapping
// in generated code later is verified by a test that already exists.
//
// Deliberately a subset: varint, fixed32, length-delimited. No groups, no packed repeated
// scalars (the schema has none), no maps.

export const WIRE_TYPE = {
    VARINT: 0,
    FIXED64: 1,
    LENGTH: 2,
    FIXED32: 5
} as const;

export type WireTypeValue = (typeof WIRE_TYPE)[keyof typeof WIRE_TYPE];

export interface FieldTag {
    field_number: number;
    wire_type: WireTypeValue;
}

const byte_at = (data: Uint8Array, index: number): number => {
    const value = data[index];
    return value === undefined ? 0 : value;
};

export class ProtoReader {
    private offset = 0;
    private failure = false;

    constructor(private readonly data: Uint8Array) {}

    get failed(): boolean {
        return this.failure;
    }

    get at_end(): boolean {
        return this.offset >= this.data.length;
    }

    private fail(): null {
        this.failure = true;
        return null;
    }

    /** Reads the next tag. Returns null at the end of the buffer or on a malformed tag. */
    next(): FieldTag | null {
        if (this.failure || this.at_end) {
            return null;
        }
        const tag = this.read_varint();
        if (tag === null) {
            return null;
        }
        const field_number = Math.floor(tag / 8);
        const kind = tag % 8;
        if (field_number === 0) {
            return this.fail();
        }
        if (kind !== 0 && kind !== 1 && kind !== 2 && kind !== 5) {
            return this.fail();  // groups were removed in proto3 and nothing here emits them
        }
        return { field_number, wire_type: kind as WireTypeValue };
    }

    /**
     * Reads a varint as a JavaScript number.
     *
     * A value above `Number.MAX_SAFE_INTEGER` is a decode failure rather than a silently
     * rounded number. Every 64-bit field in `usb.proto` is a size or a monotonic microsecond
     * count and stays far below that; a value that does not is either a different schema or
     * an attack, and both should fail closed.
     */
    read_varint(): number | null {
        if (this.failure) {
            return null;
        }
        let result = 0;
        let shift = 1;
        let consumed = 0;
        while (this.offset < this.data.length) {
            const value = byte_at(this.data, this.offset);
            this.offset += 1;
            consumed += 1;
            if (consumed > 10) {
                return this.fail();
            }
            result += (value & 0x7f) * shift;
            if (!Number.isSafeInteger(result)) {
                return this.fail();
            }
            if ((value & 0x80) === 0) {
                return result;
            }
            shift *= 128;
        }
        return this.fail();  // a varint that runs off the end of the buffer
    }

    read_uint32(): number | null {
        const value = this.read_varint();
        if (value === null) {
            return null;
        }
        return value > 0xffffffff ? this.fail() : value;
    }

    read_bool(): boolean | null {
        const value = this.read_varint();
        return value === null ? null : value !== 0;
    }

    read_float(): number | null {
        if (this.failure || this.offset + 4 > this.data.length) {
            return this.fail();
        }
        const view = new DataView(this.data.buffer, this.data.byteOffset + this.offset, 4);
        this.offset += 4;
        return view.getFloat32(0, true);
    }

    /** Returns a view into the source buffer. Nothing is sized from the declared length
     * before that length has been checked against the bytes that actually remain. */
    read_length_delimited(): Uint8Array | null {
        const declared = this.read_varint();
        if (declared === null) {
            return null;
        }
        if (declared > this.data.length - this.offset) {
            return this.fail();
        }
        const slice = this.data.subarray(this.offset, this.offset + declared);
        this.offset += declared;
        return slice;
    }

    /** Reads a bytes field, failing rather than truncating when it exceeds `max_size`. */
    read_bytes(max_size: number): Uint8Array | null {
        const slice = this.read_length_delimited();
        if (slice === null) {
            return null;
        }
        if (slice.length > max_size) {
            return this.fail();
        }
        return Uint8Array.from(slice);
    }

    read_string(max_size: number): string | null {
        const slice = this.read_bytes(max_size);
        if (slice === null) {
            return null;
        }
        return new TextDecoder().decode(slice);
    }

    read_submessage(): ProtoReader | null {
        const slice = this.read_length_delimited();
        return slice === null ? null : new ProtoReader(slice);
    }

    skip(wire_type: WireTypeValue): boolean {
        if (this.failure) {
            return false;
        }
        if (wire_type === WIRE_TYPE.VARINT) {
            return this.read_varint() !== null;
        }
        if (wire_type === WIRE_TYPE.FIXED64) {
            if (this.offset + 8 > this.data.length) {
                this.failure = true;
                return false;
            }
            this.offset += 8;
            return true;
        }
        if (wire_type === WIRE_TYPE.LENGTH) {
            return this.read_length_delimited() !== null;
        }
        if (this.offset + 4 > this.data.length) {
            this.failure = true;
            return false;
        }
        this.offset += 4;
        return true;
    }
}

/** A JavaScript number arriving at an integer field must actually be one of that field's
 * integers. Unchecked, -1 became a malformed varint that desynced every later field and
 * 2^40 became a 41-bit varint on a 32-bit field, surfacing at the device as
 * MALFORMED_PAYLOAD instead of here as an error. A throw is right: this is a programming
 * error in the caller, not a condition to encode around. */
const require_unsigned_integer = (value: number, limit: number, what: string): void => {
    if (!Number.isInteger(value) || value < 0 || value > limit) {
        throw new RangeError(`ProtoWriter: ${what} must be an integer in 0..${limit}, got ${value}`);
    }
};

/** proto3 default values are not encoded, which is what makes the output byte-identical to
 * `protoc --encode`. Integer fields refuse a value outside their domain with a RangeError. */
export class ProtoWriter {
    private readonly bytes: number[] = [];

    private write_varint(value: number): void {
        let remaining = value;
        while (remaining >= 0x80) {
            this.bytes.push((remaining % 128) + 0x80);
            remaining = Math.floor(remaining / 128);
        }
        this.bytes.push(remaining);
    }

    private write_tag(field_number: number, wire_type: WireTypeValue): void {
        this.write_varint(field_number * 8 + wire_type);
    }

    uint32_field(field_number: number, value: number): void {
        require_unsigned_integer(value, 0xffffffff, "a uint32 field");
        this.write_unsigned(field_number, value);
    }

    uint64_field(field_number: number, value: number): void {
        // The reader tops out at Number.MAX_SAFE_INTEGER too; every uint64 in usb.proto is a
        // byte count or a microsecond count and stays far below it.
        require_unsigned_integer(value, Number.MAX_SAFE_INTEGER, "a uint64 field");
        this.write_unsigned(field_number, value);
    }

    enum_field(field_number: number, value: number): void {
        require_unsigned_integer(value, 0xffffffff, "an enum field");
        this.write_unsigned(field_number, value);
    }

    private write_unsigned(field_number: number, value: number): void {
        if (value === 0) {
            return;
        }
        this.write_tag(field_number, WIRE_TYPE.VARINT);
        this.write_varint(value);
    }

    bool_field(field_number: number, value: boolean): void {
        if (!value) {
            return;
        }
        this.write_tag(field_number, WIRE_TYPE.VARINT);
        this.write_varint(1);
    }

    float_field(field_number: number, value: number): void {
        const buffer = new ArrayBuffer(4);
        new DataView(buffer).setFloat32(0, value, true);
        const view = new Uint8Array(buffer);
        if (view[0] === 0 && view[1] === 0 && view[2] === 0 && view[3] === 0) {
            return;  // positive zero is the proto3 default; negative zero is not
        }
        this.write_tag(field_number, WIRE_TYPE.FIXED32);
        for (let index = 0; index < 4; index += 1) {
            this.bytes.push(byte_at(view, index));
        }
    }

    bytes_field(field_number: number, value: Uint8Array): void {
        if (value.length === 0) {
            return;
        }
        this.write_tag(field_number, WIRE_TYPE.LENGTH);
        this.write_varint(value.length);
        for (let index = 0; index < value.length; index += 1) {
            this.bytes.push(byte_at(value, index));
        }
    }

    string_field(field_number: number, value: string): void {
        if (value.length === 0) {
            return;
        }
        this.bytes_field(field_number, new TextEncoder().encode(value));
    }

    /** A submessage is written whenever it is present, including when it encodes to zero
     * bytes: presence is meaningful for a message field where it is not for a scalar. */
    message_field(field_number: number, encoded: Uint8Array): void {
        this.write_tag(field_number, WIRE_TYPE.LENGTH);
        this.write_varint(encoded.length);
        for (let index = 0; index < encoded.length; index += 1) {
            this.bytes.push(byte_at(encoded, index));
        }
    }

    finish(): Uint8Array {
        return Uint8Array.from(this.bytes);
    }
}
