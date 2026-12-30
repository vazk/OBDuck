// The V1 provisioning bootstrap frame (vector class 12): the bytes both ends share.
//
// `docs/14-wire-format.md` § V1 provisioning bootstrap — frozen is normative (D-096), and
// `schema/testvectors/provisioning_bootstrap_v1.json` pins it. A device without project keys
// speaks only this, in ESP-NOW frames of at most 250 bytes; the Bridge forwards them unchanged.
// This file is the frame, its fragmentation and reassembly, `DISCOVERY` and `PAKE_REJECT`, the
// transcript-bound key schedule, and the sealed records. The Console's PAKE client, the
// requester's lockstep and its refusals, are in `bootstrap_client.ts`.

import { createHash, createHmac, hkdfSync } from "node:crypto";

import { aead_open, aead_seal, AEAD_TAG_SIZE } from "./aead";

export const BOOTSTRAP_MAGIC = 0xa8;
export const BOOTSTRAP_MAJOR = 1;
export const BOOTSTRAP_MINOR = 0;
export const BOOTSTRAP_HEADER_SIZE = 16;
export const BOOTSTRAP_FRAGMENT_SIZE = 234;
export const BOOTSTRAP_MAX_FRAGMENTS = 10;
export const BOOTSTRAP_MAX_MESSAGE_SIZE = BOOTSTRAP_FRAGMENT_SIZE * BOOTSTRAP_MAX_FRAGMENTS;
export const BOOTSTRAP_MAX_FRAME_SIZE = BOOTSTRAP_HEADER_SIZE + BOOTSTRAP_FRAGMENT_SIZE;
export const SESSION_ID_SIZE = 8;
/** Bytes 0 to 13, `magic` to `seq`: the AAD of a sealed record, shared by its fragments. */
export const BOOTSTRAP_AAD_SIZE = 14;
/** `seq` never wraps: at 0xFFFF the session ends. */
export const BOOTSTRAP_MAX_SEQ = 0xffff;

export const SUITE_SRP6A_3072_SHA512 = 0x01;

export const BOOTSTRAP_KIND = {
    DISCOVERY: 0x01,
    PAKE_START: 0x10,
    PAKE_CHALLENGE: 0x11,
    PAKE_PROOF: 0x12,
    PAKE_CONFIRM: 0x13,
    PAKE_REJECT: 0x14,
    SEALED: 0x20
} as const;

export const REJECT_REASON = {
    WRONG_PROOF: 1,
    LOCKED_OUT: 2,
    UNSUPPORTED_SUITE: 3,
    BAD_STATE: 4,
    BAD_PUBLIC_VALUE: 5
} as const;

export const INNER_TYPE = {
    ERROR: 0x00,
    PRODUCT_RECORD: 0x01,
    E2E_ENVELOPE: 0x02
} as const;

export const INNER_ERROR = {
    UNSUPPORTED_INNER_TYPE: 1,
    MALFORMED_INNER: 2
} as const;

export const RECORD_DIRECTION = {
    CONSOLE_TO_DEVICE: 0x01,
    DEVICE_TO_CONSOLE: 0x02
} as const;

/** At most 2340 − 16 bytes of `inner_type ‖ inner_body`. */
export const MAX_INNER_SIZE = BOOTSTRAP_MAX_MESSAGE_SIZE - AEAD_TAG_SIZE;

// --- the frame ------------------------------------------------------------------------

export interface FrameHeader {
    magic: number;
    major: number;
    minor: number;
    kind: number;
    session_id: Uint8Array;
    seq: number;
    frag_index: number;
    frag_total: number;
}

export const write_frame_header = (header: FrameHeader): Uint8Array => {
    if (header.session_id.length !== SESSION_ID_SIZE) {
        throw new RangeError(`a session_id is ${SESSION_ID_SIZE} bytes`);
    }
    const out = new Uint8Array(BOOTSTRAP_HEADER_SIZE);
    out[0] = header.magic;
    out[1] = header.major;
    out[2] = header.minor;
    out[3] = header.kind;
    out.set(header.session_id, 4);
    new DataView(out.buffer).setUint16(12, header.seq, true);
    out[14] = header.frag_index;
    out[15] = header.frag_total;
    return out;
};

/** The header of a frame at least 16 bytes long, as it stands; no rule is checked here. */
export const read_frame_header = (frame: Uint8Array): FrameHeader => ({
    magic: frame[0] as number,
    major: frame[1] as number,
    minor: frame[2] as number,
    kind: frame[3] as number,
    session_id: frame.slice(4, 12),
    seq: new DataView(frame.buffer, frame.byteOffset, frame.byteLength).getUint16(12, true),
    frag_index: frame[14] as number,
    frag_total: frame[15] as number
});

export interface FragmentOptions {
    major?: number;
    minor?: number;
}

/**
 * A message of 1 to 2340 bytes as its frames: every fragment but the last carries exactly 234
 * bytes, and fragment k starts at byte 234·k. Throws for an empty or longer message: a sender
 * refuses to send one.
 */
export const fragment_message = (
    kind: number,
    session_id: Uint8Array,
    seq: number,
    message: Uint8Array,
    options: FragmentOptions = {}
): Uint8Array[] => {
    if (message.length === 0 || message.length > BOOTSTRAP_MAX_MESSAGE_SIZE) {
        throw new RangeError(`a message is 1 to ${BOOTSTRAP_MAX_MESSAGE_SIZE} bytes, this one is ${message.length}`);
    }
    if (!Number.isInteger(seq) || seq < 0 || seq > BOOTSTRAP_MAX_SEQ) {
        throw new RangeError(`seq ${seq} is not a u16`);
    }
    const total = Math.ceil(message.length / BOOTSTRAP_FRAGMENT_SIZE);
    const frames: Uint8Array[] = [];
    for (let index = 0; index < total; index += 1) {
        const chunk = message.subarray(index * BOOTSTRAP_FRAGMENT_SIZE, (index + 1) * BOOTSTRAP_FRAGMENT_SIZE);
        const header = write_frame_header({
            magic: BOOTSTRAP_MAGIC,
            major: options.major ?? BOOTSTRAP_MAJOR,
            minor: options.minor ?? BOOTSTRAP_MINOR,
            kind,
            session_id,
            seq,
            frag_index: index,
            frag_total: total
        });
        const frame = new Uint8Array(header.length + chunk.length);
        frame.set(header, 0);
        frame.set(chunk, header.length);
        frames.push(frame);
    }
    return frames;
};

export const FRAME_FAULT = {
    LENGTH: "length",
    MAGIC: "magic",
    FRAG_TOTAL: "frag_total",
    FRAG_INDEX: "frag_index",
    EMPTY_FRAGMENT: "empty_fragment",
    SHORT_FRAGMENT: "short_fragment"
} as const;

export type FrameFaultValue = (typeof FRAME_FAULT)[keyof typeof FRAME_FAULT];

/**
 * Why a frame is malformed and dropped, or null: shorter than 16 or longer than 250 bytes, a
 * magic other than 0xA8, `frag_total` 0 or above 10, `frag_index` at or past `frag_total`, an
 * empty fragment, or a fragment before the last of other than 234 bytes. `session_id` and
 * `major` are the receiver's own checks.
 */
export const frame_fault = (frame: Uint8Array): FrameFaultValue | null => {
    if (frame.length < BOOTSTRAP_HEADER_SIZE || frame.length > BOOTSTRAP_MAX_FRAME_SIZE) {
        return FRAME_FAULT.LENGTH;
    }
    if (frame[0] !== BOOTSTRAP_MAGIC) {
        return FRAME_FAULT.MAGIC;
    }
    const frag_index = frame[14] as number;
    const frag_total = frame[15] as number;
    if (frag_total === 0 || frag_total > BOOTSTRAP_MAX_FRAGMENTS) {
        return FRAME_FAULT.FRAG_TOTAL;
    }
    if (frag_index >= frag_total) {
        return FRAME_FAULT.FRAG_INDEX;
    }
    const size = frame.length - BOOTSTRAP_HEADER_SIZE;
    if (size === 0) {
        return FRAME_FAULT.EMPTY_FRAGMENT;
    }
    if (frag_index < frag_total - 1 && size !== BOOTSTRAP_FRAGMENT_SIZE) {
        return FRAME_FAULT.SHORT_FRAGMENT;
    }
    return null;
};

export interface ReassembledMessage {
    kind: number;
    seq: number;
    message: Uint8Array;
    /** Bytes 0 to 13 of the fragment that completed it; every fragment shares them. */
    aad: Uint8Array;
}

/**
 * One message at a time. A fragment whose `seq`, `kind` or `frag_total` differs from the message
 * in progress replaces it; a repeated fragment overwrites its copy; fragments may arrive in any
 * order. Takes well-formed frames only: the caller drops malformed ones first.
 */
export class Reassembler {
    #key: string | null = null;
    #parts = new Map<number, Uint8Array>();

    add(frame: Uint8Array): ReassembledMessage | null {
        const header = read_frame_header(frame);
        const key = `${header.seq}/${header.kind}/${header.frag_total}`;
        if (key !== this.#key) {
            this.#key = key;
            this.#parts = new Map();
        }
        this.#parts.set(header.frag_index, frame.slice(BOOTSTRAP_HEADER_SIZE));
        if (this.#parts.size < header.frag_total) {
            return null;
        }
        const parts = Array.from({ length: header.frag_total }, (_, index) => this.#parts.get(index) as Uint8Array);
        const message = new Uint8Array(parts.reduce((total, part) => total + part.length, 0));
        let offset = 0;
        for (const part of parts) {
            message.set(part, offset);
            offset += part.length;
        }
        this.reset();
        return { kind: header.kind, seq: header.seq, message, aad: frame.slice(0, BOOTSTRAP_AAD_SIZE) };
    }

    reset(): void {
        this.#key = null;
        this.#parts = new Map();
    }
}

// --- DISCOVERY and PAKE_REJECT --------------------------------------------------------------

export const MAX_HW_REV_SIZE = 24;
export const DISCOVERY_FIXED_SIZE = 8;
export const MAX_WINDOW_SECONDS = 120;

export interface Discovery {
    /** C's `major` and `minor`, from the frame. */
    major: number;
    minor: number;
    session_id: Uint8Array;
    suite: number;
    device_role: number;
    window_seconds_left: number;
    capabilities: number;
    hw_rev: string;
    /** The first two bytes of `session_id` as four uppercase hexadecimal digits. */
    visual_identifier: string;
}

export const DISCOVERY_FAULT = {
    MALFORMED: "malformed",
    NOT_DISCOVERY: "not_discovery",
    /** "incompatible device firmware": the Console refuses to start. */
    INCOMPATIBLE_MAJOR: "incompatible_major"
} as const;

export type DiscoveryFaultValue = (typeof DISCOVERY_FAULT)[keyof typeof DISCOVERY_FAULT];

export const visual_identifier = (session_id: Uint8Array): string =>
    Array.from(session_id.subarray(0, 2), (value) => value.toString(16).padStart(2, "0"))
        .join("")
        .toUpperCase();

const is_printable_ascii = (bytes: Uint8Array): boolean => bytes.every((value) => value >= 0x20 && value <= 0x7e);

/**
 * Reads a `DISCOVERY` frame. Its fields are advisory, never authentication. A higher minor is
 * accepted, and bytes after `hw_rev` are ignored; a major other than 1 is refused.
 */
export const parse_discovery = (frame: Uint8Array): { ok: true; discovery: Discovery } | { ok: false; fault: DiscoveryFaultValue } => {
    if (frame_fault(frame) !== null) {
        return { ok: false, fault: DISCOVERY_FAULT.MALFORMED };
    }
    const header = read_frame_header(frame);
    if (header.kind !== BOOTSTRAP_KIND.DISCOVERY || header.seq !== 0 || header.frag_total !== 1) {
        return { ok: false, fault: DISCOVERY_FAULT.NOT_DISCOVERY };
    }
    if (header.major !== BOOTSTRAP_MAJOR) {
        return { ok: false, fault: DISCOVERY_FAULT.INCOMPATIBLE_MAJOR };
    }
    if (header.session_id.every((value) => value === 0)) {
        return { ok: false, fault: DISCOVERY_FAULT.MALFORMED };
    }
    const body = frame.subarray(BOOTSTRAP_HEADER_SIZE);
    if (body.length < DISCOVERY_FIXED_SIZE) {
        return { ok: false, fault: DISCOVERY_FAULT.MALFORMED };
    }
    const hw_rev_len = body[3] as number;
    const window_seconds_left = body[2] as number;
    if (hw_rev_len > MAX_HW_REV_SIZE || body.length < DISCOVERY_FIXED_SIZE + hw_rev_len || window_seconds_left > MAX_WINDOW_SECONDS) {
        return { ok: false, fault: DISCOVERY_FAULT.MALFORMED };
    }
    const hw_rev = body.subarray(DISCOVERY_FIXED_SIZE, DISCOVERY_FIXED_SIZE + hw_rev_len);
    if (!is_printable_ascii(hw_rev)) {
        return { ok: false, fault: DISCOVERY_FAULT.MALFORMED };
    }
    return {
        ok: true,
        discovery: {
            major: header.major,
            minor: header.minor,
            session_id: header.session_id,
            suite: body[0] as number,
            device_role: body[1] as number,
            window_seconds_left,
            capabilities: new DataView(body.buffer, body.byteOffset, body.byteLength).getUint32(4, true),
            hw_rev: Buffer.from(hw_rev).toString("ascii"),
            visual_identifier: visual_identifier(header.session_id)
        }
    };
};

export interface PakeReject {
    reason: number;
    attempts_left: number;
}

/** `reason ‖ attempts_left`, or null when shorter. Unauthenticated: "this attempt failed". */
export const parse_reject = (message: Uint8Array): PakeReject | null =>
    message.length < 2 ? null : { reason: message[0] as number, attempts_left: message[1] as number };

// --- the key schedule and sealed records ----------------------------------------------------

export const LABEL_TRANSCRIPT = "OBDuck/pake/transcript/v1";
export const LABEL_CONSOLE_TO_DEVICE = "OBDuck/pake/console-to-device/v1";
export const LABEL_DEVICE_TO_CONSOLE = "OBDuck/pake/device-to-console/v1";

const label_bytes = (label: string): Buffer => Buffer.concat([Buffer.from(label, "ascii"), Buffer.of(0)]);

export interface TranscriptInputs {
    session_id: Uint8Array;
    suite: number;
    salt: Uint8Array;
    /** A, 384 bytes. */
    a_public: Uint8Array;
    /** B, padded to 384 bytes. */
    b_public: Uint8Array;
    m1: Uint8Array;
    m2: Uint8Array;
    /** K, 64 bytes. */
    session_key: Uint8Array;
}

export interface SessionKeys {
    readonly transcript_hash: Uint8Array;
    readonly prk: Uint8Array;
    readonly k_c2d: Uint8Array;
    readonly k_d2c: Uint8Array;
}

/** TH, then HKDF-SHA256 with TH as the salt and K as the IKM, one labelled Expand per direction. */
export const derive_session_keys = (inputs: TranscriptInputs): SessionKeys => {
    const transcript_hash = new Uint8Array(
        createHash("sha256")
            .update(label_bytes(LABEL_TRANSCRIPT))
            .update(inputs.session_id)
            .update(Uint8Array.of(inputs.suite))
            .update(inputs.salt)
            .update(inputs.a_public)
            .update(inputs.b_public)
            .update(inputs.m1)
            .update(inputs.m2)
            .digest()
    );
    const expand = (label: string): Uint8Array =>
        new Uint8Array(hkdfSync("sha256", inputs.session_key, transcript_hash, label_bytes(label), 32));
    return {
        transcript_hash,
        prk: new Uint8Array(createHmac("sha256", transcript_hash).update(inputs.session_key).digest()),
        k_c2d: expand(LABEL_CONSOLE_TO_DEVICE),
        k_d2c: expand(LABEL_DEVICE_TO_CONSOLE)
    };
};

/** `dir ‖ 0x00 0x00 ‖ seq (u32 LE) ‖ 0x00 × 5`. */
export const record_nonce = (direction: number, seq: number): Uint8Array => {
    const out = new Uint8Array(12);
    out[0] = direction;
    new DataView(out.buffer).setUint32(3, seq, true);
    return out;
};

/** The AAD of a sealed record: its frames' bytes 0 to 13. */
export const record_aad = (session_id: Uint8Array, seq: number, options: FragmentOptions = {}): Uint8Array =>
    write_frame_header({
        magic: BOOTSTRAP_MAGIC,
        major: options.major ?? BOOTSTRAP_MAJOR,
        minor: options.minor ?? BOOTSTRAP_MINOR,
        kind: BOOTSTRAP_KIND.SEALED,
        session_id,
        seq,
        frag_index: 0,
        frag_total: 0
    }).slice(0, BOOTSTRAP_AAD_SIZE);

/** `ChaCha20-Poly1305(key, nonce, AAD, inner) ‖ tag`, the message a `SEALED` frame carries. */
export const seal_record = (key: Uint8Array, direction: number, aad: Uint8Array, seq: number, inner: Uint8Array): Uint8Array => {
    if (inner.length > MAX_INNER_SIZE) {
        throw new RangeError(`an inner message is at most ${MAX_INNER_SIZE} bytes`);
    }
    return aead_seal(key, record_nonce(direction, seq), aad, inner);
};

export const open_record = (key: Uint8Array, direction: number, aad: Uint8Array, seq: number, sealed: Uint8Array): Uint8Array | null =>
    aead_open(key, record_nonce(direction, seq), aad, sealed);

/** `inner_type ‖ inner_body`. */
export const inner_message = (inner_type: number, body: Uint8Array): Uint8Array => {
    const out = new Uint8Array(1 + body.length);
    out[0] = inner_type;
    out.set(body, 1);
    return out;
};

export interface InnerMessage {
    inner_type: number;
    body: Uint8Array;
}

/** Null for an empty inner message, which C answers `ERROR 2`. */
export const parse_inner = (inner: Uint8Array): InnerMessage | null =>
    inner.length === 0 ? null : { inner_type: inner[0] as number, body: inner.slice(1) };

/** An `ERROR` inner body's code, or null when it is not one. */
export const inner_error_code = (inner: InnerMessage): number | null =>
    inner.inner_type === INNER_TYPE.ERROR && inner.body.length >= 2
        ? new DataView(inner.body.buffer, inner.body.byteOffset, inner.body.byteLength).getUint16(0, true)
        : null;
