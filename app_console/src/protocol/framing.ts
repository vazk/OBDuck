// Record framing: COBS, CRC-16/CCITT-FALSE, the 16-byte `UsbHeader`, and the ordered
// receive-side validation.
//
// This is the Console half of the same specification the firmware component implements, and
// both run `schema/testvectors/usb_framing_cases_v1.json` and `usb_framing_failures_v1.json`.
// Where the two disagree, the vector file is right.
//
// The reader holds one fixed buffer sized from the frozen encoded limit and never grows it.
// A declared length is never used to size anything: the specification's "must never allocate
// based on an unvalidated length" is as true in a renderer process as it is in firmware, and
// `fuzz.test.ts` asserts the buffer's byte length is unchanged after a hostile stream.

import {
    CRC_SIZE,
    DELIMITER,
    FLAG_EVENT,
    FLAG_REQUEST,
    FLAG_RESERVED_MASK,
    FLAG_RESPONSE,
    HEADER_SIZE,
    MAGIC_0,
    MAGIC_1,
    MAX_COBS_RECORD_SIZE,
    MAX_DECODED_RECORD_SIZE,
    MAX_PAYLOAD_SIZE,
    MESSAGE_TYPE,
    MIN_DECODED_RECORD_SIZE,
    PROTOCOL_MAJOR,
    PROTOCOL_MINOR
} from "./usb_constants";

export interface UsbHeader {
    magic_0: number;
    magic_1: number;
    major: number;
    minor: number;
    message_type: number;
    flags: number;
    request_id: number;
    payload_length: number;
}

/**
 * The receive checks, in the order the specification states them.
 *
 * The order is not cosmetic. A record that fails two checks reports the earlier one, so a
 * peer speaking another protocol entirely is reported as bad magic rather than sending an
 * operator to look for a bad cable.
 */
export const RECORD_ERROR = {
    NONE: "none",
    TOO_SHORT: "too_short",
    BAD_MAGIC: "bad_magic",
    UNSUPPORTED_MAJOR: "unsupported_major",
    BAD_FLAGS: "bad_flags",
    LENGTH_MISMATCH: "length_mismatch",
    TOO_LONG: "too_long",
    BAD_CRC: "bad_crc"
} as const;

export type RecordErrorValue = (typeof RECORD_ERROR)[keyof typeof RECORD_ERROR];

export const DISCARD_REASON = {
    NONE: "none",
    EMPTY_DELIMITER: "empty_delimiter",
    MALFORMED_COBS: "malformed_cobs",
    OVERSIZE: "oversize",
    INVALID_RECORD: "invalid_record"
} as const;

export type DiscardReasonValue = (typeof DISCARD_REASON)[keyof typeof DISCARD_REASON];

export interface ValidationResult {
    error: RecordErrorValue;
    header_parsed: boolean;
    crc_valid: boolean;
    /**
     * True only for a structurally valid Hello REQUEST with a valid CRC whose major is
     * unsupported. That single case gets a Hello response reporting `UNSUPPORTED_MAJOR`;
     * every other record under an unsupported major is discarded without processing.
     */
    version_reply_allowed: boolean;
    header: UsbHeader | null;
    payload: Uint8Array;
}

export interface ReceiveOutcome {
    status: "record" | "discarded";
    reason: DiscardReasonValue;
    validation: ValidationResult;
    /** The decoded record, valid only until the next push. */
    record: Uint8Array;
}

const byte_at = (data: Uint8Array, index: number): number => {
    const value = data[index];
    return value === undefined ? 0 : value;
};

export const make_header = (fields: Partial<UsbHeader>): UsbHeader => ({
    magic_0: MAGIC_0,
    magic_1: MAGIC_1,
    major: PROTOCOL_MAJOR,
    minor: PROTOCOL_MINOR,
    message_type: 0,
    flags: 0,
    request_id: 0,
    payload_length: 0,
    ...fields
});

/** CRC-16/CCITT-FALSE: polynomial 0x1021, initial 0xffff, no reflection, final XOR 0x0000. */
export const crc16_ccitt_false = (data: Uint8Array, length: number = data.length): number => {
    let crc = 0xffff;
    for (let index = 0; index < length; index += 1) {
        crc ^= byte_at(data, index) << 8;
        for (let bit = 0; bit < 8; bit += 1) {
            crc = (crc & 0x8000) !== 0 ? ((crc << 1) ^ 0x1021) & 0xffff : (crc << 1) & 0xffff;
        }
    }
    return crc & 0xffff;
};

export const write_header = (header: UsbHeader): Uint8Array => {
    const out = new Uint8Array(HEADER_SIZE);
    const view = new DataView(out.buffer);
    out[0] = header.magic_0 & 0xff;
    out[1] = header.magic_1 & 0xff;
    out[2] = header.major & 0xff;
    out[3] = header.minor & 0xff;
    view.setUint16(4, header.message_type & 0xffff, true);
    view.setUint16(6, header.flags & 0xffff, true);
    view.setUint32(8, header.request_id >>> 0, true);
    view.setUint32(12, header.payload_length >>> 0, true);
    return out;
};

export const read_header = (record: Uint8Array): UsbHeader => {
    const view = new DataView(record.buffer, record.byteOffset, record.byteLength);
    return {
        magic_0: byte_at(record, 0),
        magic_1: byte_at(record, 1),
        major: byte_at(record, 2),
        minor: byte_at(record, 3),
        message_type: view.getUint16(4, true),
        flags: view.getUint16(6, true),
        request_id: view.getUint32(8, true),
        payload_length: view.getUint32(12, true)
    };
};

/** Encodes one COBS block. The trailing delimiter is added by `encode_record`. */
export const cobs_encode = (input: Uint8Array): Uint8Array => {
    const output = new Uint8Array(input.length + Math.floor(input.length / 254) + 2);
    let code_index = 0;
    let write_index = 1;
    let code = 1;

    for (let read_index = 0; read_index < input.length; read_index += 1) {
        const value = byte_at(input, read_index);
        if (value === 0) {
            output[code_index] = code;
            code = 1;
            code_index = write_index;
            write_index += 1;
            continue;
        }
        output[write_index] = value;
        write_index += 1;
        code += 1;
        if (code === 0xff) {
            output[code_index] = code;
            code = 1;
            code_index = write_index;
            write_index += 1;
        }
    }
    output[code_index] = code;
    return output.subarray(0, write_index);
};

/**
 * Decodes one delimiter-free COBS block into `out`.
 *
 * Returns the decoded length, or -1 for a zero code byte, a block that overruns the input, or
 * output that would exceed `out`. Malformed COBS is a discard, never a truncated success.
 */
export const cobs_decode_into = (input: Uint8Array, out: Uint8Array): number => {
    if (input.length === 0) {
        return -1;
    }
    let read_index = 0;
    let write_index = 0;

    while (read_index < input.length) {
        const code = byte_at(input, read_index);
        if (code === 0) {
            return -1;
        }
        read_index += 1;
        const run = code - 1;
        if (read_index + run > input.length) {
            return -1;
        }
        if (write_index + run > out.length) {
            return -1;
        }
        for (let offset = 0; offset < run; offset += 1) {
            out[write_index + offset] = byte_at(input, read_index + offset);
        }
        write_index += run;
        read_index += run;
        if (code !== 0xff && read_index < input.length) {
            if (write_index >= out.length) {
                return -1;
            }
            out[write_index] = 0;
            write_index += 1;
        }
    }
    return write_index;
};

export const cobs_decode = (input: Uint8Array): Uint8Array | null => {
    const out = new Uint8Array(MAX_DECODED_RECORD_SIZE);
    const length = cobs_decode_into(input, out);
    return length < 0 ? null : out.subarray(0, length);
};

const EMPTY = new Uint8Array(0);

const failed_validation = (error: RecordErrorValue): ValidationResult => ({
    error,
    header_parsed: false,
    crc_valid: false,
    version_reply_allowed: false,
    header: null,
    payload: EMPTY
});

/** Validates a decoded record in the specified order. */
export const validate_record = (record: Uint8Array): ValidationResult => {
    // 1. decoded length at least 18
    if (record.length < MIN_DECODED_RECORD_SIZE) {
        return failed_validation(RECORD_ERROR.TOO_SHORT);
    }

    const header = read_header(record);

    // 2. magic. An unknown magic is discarded silently; there is nothing to reply to.
    if (header.magic_0 !== MAGIC_0 || header.magic_1 !== MAGIC_1) {
        return {
            error: RECORD_ERROR.BAD_MAGIC,
            header_parsed: true,
            crc_valid: false,
            version_reply_allowed: false,
            header,
            payload: EMPTY
        };
    }

    // 3. supported major. Recorded but not returned yet: a version-mismatch reply is owed to
    // a structurally valid Hello request with a valid CRC, and proving that needs checks 4
    // to 7. Only the first failure is kept, so the reported order is still the specified one.
    // Failures are collected in the specified order and the first one is reported, which is
    // how "a record that fails two checks reports the earlier one" is expressed without a
    // cascade of early returns that would skip the checks a version reply depends on.
    const failures: RecordErrorValue[] = [];

    if (header.major !== PROTOCOL_MAJOR) {
        failures.push(RECORD_ERROR.UNSUPPORTED_MAJOR);
    }

    // 4. flags / request-ID relationship
    const is_request = (header.flags & FLAG_REQUEST) !== 0;
    const is_response = (header.flags & FLAG_RESPONSE) !== 0;
    const is_event = (header.flags & FLAG_EVENT) !== 0;
    const role_count = (is_request ? 1 : 0) + (is_response ? 1 : 0) + (is_event ? 1 : 0);
    if (role_count !== 1 || (header.flags & FLAG_RESERVED_MASK) !== 0) {
        failures.push(RECORD_ERROR.BAD_FLAGS);
    } else if (is_event) {
        if (header.request_id !== 0) {
            failures.push(RECORD_ERROR.BAD_FLAGS);
        }
    } else if (header.request_id === 0) {
        failures.push(RECORD_ERROR.BAD_FLAGS);
    }

    // 5. declared payload length, by subtraction so a length near 2^32 cannot overflow
    const actual_payload_length = record.length - MIN_DECODED_RECORD_SIZE;
    if (header.payload_length !== actual_payload_length) {
        failures.push(RECORD_ERROR.LENGTH_MISMATCH);
    }

    // 6. maximum length
    if (header.payload_length > MAX_PAYLOAD_SIZE) {
        failures.push(RECORD_ERROR.TOO_LONG);
    }

    // 7. CRC over UsbHeader || payload
    const expected = crc16_ccitt_false(record, record.length - CRC_SIZE);
    const carried =
        byte_at(record, record.length - 2) | (byte_at(record, record.length - 1) << 8);
    const crc_valid = expected === carried;
    if (!crc_valid) {
        failures.push(RECORD_ERROR.BAD_CRC);
    }

    const error: RecordErrorValue = failures[0] ?? RECORD_ERROR.NONE;
    return {
        error,
        header_parsed: true,
        crc_valid,
        version_reply_allowed:
            error === RECORD_ERROR.UNSUPPORTED_MAJOR &&
            crc_valid &&
            is_request &&
            header.message_type === MESSAGE_TYPE.HELLO &&
            header.payload_length === actual_payload_length &&
            header.payload_length <= MAX_PAYLOAD_SIZE,
        header,
        payload: record.subarray(HEADER_SIZE, HEADER_SIZE + actual_payload_length)
    };
};

/**
 * Builds one complete wire record: `COBS(UsbHeader || payload || CRC) || 0x00`.
 *
 * Returns null for an oversized payload or a header whose `payload_length` disagrees with the
 * payload. It does not correct the caller: a transmitter that quietly fixes a mismatch hides
 * the bug on the receiving end.
 */
export const encode_record = (header: UsbHeader, payload: Uint8Array): Uint8Array | null => {
    if (payload.length > MAX_PAYLOAD_SIZE || header.payload_length !== payload.length) {
        return null;
    }
    const record = new Uint8Array(HEADER_SIZE + payload.length + CRC_SIZE);
    record.set(write_header(header), 0);
    record.set(payload, HEADER_SIZE);
    const body_length = HEADER_SIZE + payload.length;
    const crc = crc16_ccitt_false(record, body_length);
    record[body_length] = crc & 0xff;
    record[body_length + 1] = (crc >> 8) & 0xff;

    const encoded = cobs_encode(record);
    if (encoded.length > MAX_COBS_RECORD_SIZE) {
        return null;
    }
    const wire = new Uint8Array(encoded.length + 1);
    wire.set(encoded, 0);
    wire[encoded.length] = DELIMITER;
    return wire;
};

/**
 * Accumulates bytes until a delimiter, decodes, and validates.
 *
 * Fixed buffers only. After reaching the encoded limit without a delimiter it stops storing
 * and discards through the next delimiter, so a peer that never delimits costs no memory.
 */
export class RecordReader {
    private readonly encoded = new Uint8Array(MAX_COBS_RECORD_SIZE);
    private readonly decoded = new Uint8Array(MAX_DECODED_RECORD_SIZE);
    private encoded_length = 0;
    private overflowed = false;
    private high_water_mark = 0;

    /** Feeds one byte. Returns null while more bytes are needed. */
    push(value: number): ReceiveOutcome | null {
        if (value !== DELIMITER) {
            if (this.encoded_length < MAX_COBS_RECORD_SIZE) {
                this.encoded[this.encoded_length] = value & 0xff;
                this.encoded_length += 1;
                if (this.encoded_length > this.high_water_mark) {
                    this.high_water_mark = this.encoded_length;
                }
            } else {
                this.overflowed = true;
            }
            return null;
        }

        const was_overflowed = this.overflowed;
        const encoded_length = this.encoded_length;
        this.encoded_length = 0;
        this.overflowed = false;

        if (was_overflowed) {
            return {
                status: "discarded",
                reason: DISCARD_REASON.OVERSIZE,
                validation: failed_validation(RECORD_ERROR.TOO_LONG),
                record: EMPTY
            };
        }
        if (encoded_length === 0) {
            return {
                status: "discarded",
                reason: DISCARD_REASON.EMPTY_DELIMITER,
                validation: failed_validation(RECORD_ERROR.TOO_SHORT),
                record: EMPTY
            };
        }

        const decoded_length = cobs_decode_into(
            this.encoded.subarray(0, encoded_length),
            this.decoded
        );
        if (decoded_length < 0) {
            return {
                status: "discarded",
                reason: DISCARD_REASON.MALFORMED_COBS,
                validation: failed_validation(RECORD_ERROR.TOO_SHORT),
                record: EMPTY
            };
        }

        const record = this.decoded.subarray(0, decoded_length);
        const validation = validate_record(record);
        if (validation.error !== RECORD_ERROR.NONE) {
            return {
                status: "discarded",
                reason: DISCARD_REASON.INVALID_RECORD,
                validation,
                record
            };
        }
        return { status: "record", reason: DISCARD_REASON.NONE, validation, record };
    }

    /** Feeds a chunk and returns every decided outcome, in order. */
    push_chunk(data: Uint8Array): ReceiveOutcome[] {
        const outcomes: ReceiveOutcome[] = [];
        for (let index = 0; index < data.length; index += 1) {
            const outcome = this.push(byte_at(data, index));
            if (outcome !== null) {
                // The record and payload views are only valid until the next push, so a
                // caller collecting outcomes gets its own copies.
                outcomes.push({
                    ...outcome,
                    record: Uint8Array.from(outcome.record),
                    validation: {
                        ...outcome.validation,
                        payload: Uint8Array.from(outcome.validation.payload)
                    }
                });
            }
        }
        return outcomes;
    }

    reset(): void {
        this.encoded_length = 0;
        this.overflowed = false;
    }

    /** Highest number of encoded bytes ever held. Never exceeds the frozen limit. */
    get high_water(): number {
        return this.high_water_mark;
    }

    /** Byte length of the internal buffers. Constant for the life of the reader. */
    get buffer_bytes(): number {
        return this.encoded.byteLength + this.decoded.byteLength;
    }
}
