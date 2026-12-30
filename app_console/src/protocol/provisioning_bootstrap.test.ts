// Wire-format class 12, the Console's half: `schema/testvectors/provisioning_bootstrap_v1.json`.
//
// The file's `how_to_run` is the contract. The Console computes A, x, u, S, K, M1 and M2 from
// each SRP case's code, salt, a and B, byte for byte; derives TH, the PRK and both record keys;
// fragments and reassembles every frame; seals and opens every sealed record; replays the
// fragmentation, reassembly and malformed cases; drives its PAKE client through every scenario
// with `a_draws_hex` as its random source, building exactly the `in` frames of each step that
// comes from a genuine request and accepting the `out` frames; and refuses or accepts each
// requester case as its `expect` says. The Gauge firmware runs the same file as device C.

import { describe, expect, it } from "vitest";

import {
    as_array,
    as_number,
    as_string,
    bytes_from_hex,
    field_of,
    has_field,
    hex_field,
    hex_from_bytes,
    load_vector,
    number_field,
    string_field
} from "./vector_corpus";
import type { JsonValue } from "./vector_corpus";
import {
    bigint_to_bytes,
    bytes_to_bigint,
    minimal,
    mod_pow,
    SETUP_CODE_PATTERN,
    SRP_G,
    SRP_IDENTITY,
    SRP_K,
    SRP_LENGTH,
    SRP_N,
    SRP_N_HEX,
    srp_client_public,
    srp_process_challenge,
    srp_u,
    srp_verifier,
    srp_verify_m2,
    srp_x
} from "./srp6a";
import {
    BOOTSTRAP_FRAGMENT_SIZE,
    BOOTSTRAP_HEADER_SIZE,
    BOOTSTRAP_KIND,
    BOOTSTRAP_MAGIC,
    BOOTSTRAP_MAJOR,
    BOOTSTRAP_MAX_FRAGMENTS,
    BOOTSTRAP_MAX_FRAME_SIZE,
    BOOTSTRAP_MAX_MESSAGE_SIZE,
    BOOTSTRAP_MINOR,
    derive_session_keys,
    DISCOVERY_FAULT,
    fragment_message,
    frame_fault,
    INNER_ERROR,
    inner_error_code,
    INNER_TYPE,
    LABEL_CONSOLE_TO_DEVICE,
    LABEL_DEVICE_TO_CONSOLE,
    LABEL_TRANSCRIPT,
    open_record,
    parse_discovery,
    parse_inner,
    parse_reject,
    read_frame_header,
    Reassembler,
    record_aad,
    record_nonce,
    RECORD_DIRECTION,
    REJECT_REASON,
    seal_record,
    SUITE_SRP6A_3072_SHA512,
    visual_identifier
} from "./bootstrap_frame";
import type { SessionKeys } from "./bootstrap_frame";
import {
    BootstrapClient,
    CLIENT_ABORT,
    CLIENT_PHASE,
    CLIENT_REFUSAL,
    IGNORED,
    MAX_SENDS,
    MAX_STARTS_PER_CODE,
    retransmit_delay_ms
} from "./bootstrap_client";
import type { ClientEvent, ClientRefusalValue, ClientSend, IgnoredValue } from "./bootstrap_client";
import { read_header } from "./framing";
import { FLAG_REQUEST, FLAG_RESPONSE, MESSAGE_TYPE } from "./usb_constants";

// --- the corpus -----------------------------------------------------------------------

const file = load_vector("provisioning_bootstrap_v1.json");
const constants = field_of(file, "constants");
const srp = field_of(file, "srp");
const srp_cases = as_array(field_of(srp, "cases"));
const SESSION_ID = hex_field(field_of(constants, "visual_identifier"), "session_id_hex");

const srp_case = (name: string): JsonValue => {
    const found = srp_cases.find((entry) => string_field(entry, "name") === name);
    if (found === undefined) {
        throw new Error(`no SRP case ${name}`);
    }
    return found;
};

const hexes = (value: JsonValue): Uint8Array[] => as_array(value).map((entry) => bytes_from_hex(as_string(entry)));
const hex_list = (frames: readonly Uint8Array[]): string[] => frames.map(hex_from_bytes);

/** A random source that returns the scripted draws in order and fails when they run out. */
const scripted = (draws: Uint8Array[]) => (count: number): Uint8Array => {
    const next = draws.shift();
    if (next === undefined) {
        throw new Error("the scripted random source has no draw left");
    }
    expect(next.length).toBe(count);
    return next;
};

/** Feeds frames to the client; returns the last event that is not "incomplete". */
const feed = (client: BootstrapClient, frames: readonly Uint8Array[]): ClientEvent => {
    let last: ClientEvent = { kind: "incomplete" };
    for (const frame of frames) {
        const event = client.receive(frame);
        if (event.kind !== "incomplete") {
            last = event;
        }
    }
    return last;
};

const frames_of = (send: ClientSend): Uint8Array[] => {
    if (!send.ok) {
        throw new Error(`the client refused: ${send.refusal}`);
    }
    return send.frames;
};

// --- constants ------------------------------------------------------------------------------

describe("class 12 constants", () => {
    it("are this module's", () => {
        expect(number_field(constants, "magic")).toBe(BOOTSTRAP_MAGIC);
        expect(number_field(constants, "major")).toBe(BOOTSTRAP_MAJOR);
        expect(number_field(constants, "minor")).toBe(BOOTSTRAP_MINOR);
        expect(number_field(constants, "header_bytes")).toBe(BOOTSTRAP_HEADER_SIZE);
        expect(number_field(constants, "fragment_bytes")).toBe(BOOTSTRAP_FRAGMENT_SIZE);
        expect(number_field(constants, "max_fragments")).toBe(BOOTSTRAP_MAX_FRAGMENTS);
        expect(number_field(constants, "max_message_bytes")).toBe(BOOTSTRAP_MAX_MESSAGE_SIZE);
        expect(number_field(constants, "max_frame_bytes")).toBe(BOOTSTRAP_MAX_FRAME_SIZE);
        expect(number_field(constants, "suite")).toBe(SUITE_SRP6A_3072_SHA512);
        expect(number_field(constants, "max_failed_proofs")).toBe(MAX_STARTS_PER_CODE);
        const kinds = field_of(constants, "kinds");
        for (const [name, value] of Object.entries(BOOTSTRAP_KIND)) {
            expect(number_field(kinds, name), name).toBe(value);
        }
        const reasons = field_of(constants, "reject_reasons");
        for (const [name, value] of Object.entries(REJECT_REASON)) {
            expect(number_field(reasons, name), name).toBe(value);
        }
        const inner_types = field_of(constants, "inner_types");
        for (const [name, value] of Object.entries(INNER_TYPE)) {
            expect(number_field(inner_types, name), name).toBe(value);
        }
        const inner_errors = field_of(constants, "inner_errors");
        for (const [name, value] of Object.entries(INNER_ERROR)) {
            expect(number_field(inner_errors, name), name).toBe(value);
        }
        const directions = field_of(constants, "directions");
        expect(number_field(directions, "console_to_device")).toBe(RECORD_DIRECTION.CONSOLE_TO_DEVICE);
        expect(number_field(directions, "device_to_console")).toBe(RECORD_DIRECTION.DEVICE_TO_CONSOLE);
        const labels = field_of(constants, "labels_ascii");
        expect(string_field(labels, "transcript")).toBe(LABEL_TRANSCRIPT);
        expect(string_field(labels, "console_to_device")).toBe(LABEL_CONSOLE_TO_DEVICE);
        expect(string_field(labels, "device_to_console")).toBe(LABEL_DEVICE_TO_CONSOLE);
    });

    it("shows the visual identifier as C does", () => {
        expect(visual_identifier(SESSION_ID)).toBe(string_field(field_of(constants, "visual_identifier"), "shown"));
    });
});

// --- SRP6a ------------------------------------------------------------------------------------

describe("class 12 SRP6a, as esp_srp.c computes it", () => {
    const group = field_of(srp, "group");

    it("uses RFC 5054's 3072-bit group, g = 5, SHA-512, and k = H(PAD(N) ‖ PAD(g))", () => {
        expect(string_field(group, "N_hex")).toBe(SRP_N_HEX);
        expect(BigInt(number_field(group, "g"))).toBe(SRP_G);
        expect(string_field(group, "hash")).toBe("SHA-512");
        expect(hex_from_bytes(bigint_to_bytes(SRP_K, 64))).toBe(string_field(group, "k_hex"));
        expect(string_field(group, "identity_ascii")).toBe(SRP_IDENTITY);
    });

    for (const entry of srp_cases) {
        const name = string_field(entry, "name");
        it(`${name}: A, x, v, u, S, K, M1 and M2 byte for byte from the code, salt, a and B`, () => {
            const code = string_field(entry, "code_ascii");
            const salt = hex_field(entry, "salt_hex");
            const secret = hex_field(entry, "a_hex");
            const b_public = hex_field(entry, "B_hex");
            expect(b_public.length).toBe(SRP_LENGTH);
            expect(hex_from_bytes(minimal(b_public))).toBe(string_field(entry, "B_min_hex"));
            expect(minimal(b_public).length).toBe(number_field(entry, "B_min_length"));

            const a_public = srp_client_public(secret);
            expect(hex_from_bytes(a_public)).toBe(string_field(entry, "A_hex"));
            expect(hex_from_bytes(bigint_to_bytes(srp_x(salt, code), 64))).toBe(string_field(entry, "x_hex"));
            expect(hex_from_bytes(bigint_to_bytes(srp_verifier(salt, code)))).toBe(string_field(entry, "verifier_min_hex"));
            expect(hex_from_bytes(bigint_to_bytes(srp_u(a_public, b_public), 64))).toBe(string_field(entry, "u_hex"));

            const outcome = srp_process_challenge(secret, a_public, salt, b_public, code);
            expect(outcome.ok).toBe(true);
            if (!outcome.ok) {
                return;
            }
            expect(hex_from_bytes(outcome.proof.s_min)).toBe(string_field(entry, "S_min_hex"));
            expect(outcome.proof.s_min.length).toBe(number_field(entry, "S_min_length"));
            expect(hex_from_bytes(outcome.proof.session_key)).toBe(string_field(entry, "K_hex"));
            expect(hex_from_bytes(outcome.proof.m1)).toBe(string_field(entry, "M1_hex"));
            expect(hex_from_bytes(outcome.proof.expected_m2)).toBe(string_field(entry, "M2_hex"));
            expect(srp_verify_m2(outcome.proof.expected_m2, hex_field(entry, "M2_hex"))).toBe(true);
        });

        it(`${name}: B is what C sends for b, so the case is the device's too`, () => {
            const v = srp_verifier(hex_field(entry, "salt_hex"), string_field(entry, "code_ascii"));
            const b = bytes_to_bigint(hex_field(entry, "b_hex"));
            const b_value = (SRP_K * v + mod_pow(SRP_G, b, SRP_N)) % SRP_N;
            expect(hex_from_bytes(bigint_to_bytes(b_value, SRP_LENGTH))).toBe(string_field(entry, "B_hex"));
        });
    }

    it("the wrong code gives another M1, the one C refuses", () => {
        const wrong = field_of(srp, "wrong_code");
        const entry = srp_case(string_field(wrong, "against_case"));
        const secret = hex_field(entry, "a_hex");
        const outcome = srp_process_challenge(
            secret,
            srp_client_public(secret),
            hex_field(entry, "salt_hex"),
            hex_field(entry, "B_hex"),
            string_field(wrong, "typed_code_ascii")
        );
        expect(outcome.ok && hex_from_bytes(outcome.proof.m1)).toBe(string_field(wrong, "M1_hex"));
        expect(string_field(wrong, "M1_hex")).not.toBe(string_field(entry, "M1_hex"));
    });

    it("reproduces ESP-IDF's published wifiprov verifier and its B, which anchors x and v", () => {
        const anchor = field_of(srp, "external_anchor");
        const salt = hex_field(anchor, "salt_hex");
        const password = string_field(anchor, "password_ascii");
        const v = srp_verifier(salt, password, string_field(anchor, "identity_ascii"));
        expect(hex_from_bytes(bigint_to_bytes(v))).toBe(string_field(anchor, "verifier_min_hex"));
        const b = bytes_to_bigint(hex_field(anchor, "b_hex"));
        const b_value = (SRP_K * v + mod_pow(SRP_G, b, SRP_N)) % SRP_N;
        expect(hex_from_bytes(bigint_to_bytes(b_value))).toBe(string_field(anchor, "B_min_hex"));
    });

    it("accepts as a typed code every code C can draw", () => {
        for (const entry of as_array(field_of(field_of(srp, "code_draw"), "cases"))) {
            const code = field_of(entry, "code_ascii");
            if (code !== null) {
                expect(SETUP_CODE_PATTERN.test(as_string(code)), as_string(code)).toBe(true);
            }
        }
        expect(SETUP_CODE_PATTERN.test("1234567")).toBe(false);
        expect(SETUP_CODE_PATTERN.test("1234-5678")).toBe(false);
    });
});

// --- the key schedule -----------------------------------------------------------------------

const keys_of_case = (name: string, session_id: Uint8Array = SESSION_ID): SessionKeys => {
    const entry = srp_case(name);
    return derive_session_keys({
        session_id,
        suite: SUITE_SRP6A_3072_SHA512,
        salt: hex_field(entry, "salt_hex"),
        a_public: hex_field(entry, "A_hex"),
        b_public: hex_field(entry, "B_hex"),
        m1: hex_field(entry, "M1_hex"),
        m2: hex_field(entry, "M2_hex"),
        session_key: hex_field(entry, "K_hex")
    });
};

describe("class 12 key schedule", () => {
    for (const entry of as_array(field_of(file, "key_schedule"))) {
        const name = string_field(entry, "srp_case");
        it(`${name}: TH, the PRK, k_c2d and k_d2c`, () => {
            expect(number_field(entry, "suite")).toBe(SUITE_SRP6A_3072_SHA512);
            const keys = keys_of_case(name, hex_field(entry, "session_id_hex"));
            expect(hex_from_bytes(keys.transcript_hash)).toBe(string_field(entry, "TH_hex"));
            expect(hex_from_bytes(keys.prk)).toBe(string_field(entry, "prk_hex"));
            expect(hex_from_bytes(keys.k_c2d)).toBe(string_field(entry, "k_c2d_hex"));
            expect(hex_from_bytes(keys.k_d2c)).toBe(string_field(entry, "k_d2c_hex"));
        });
    }
});

// --- frames -----------------------------------------------------------------------------------

const frame_cases = as_array(field_of(file, "frames"));
const frame_case = (name: string): JsonValue => {
    const found = frame_cases.find((entry) => string_field(entry, "name") === name);
    if (found === undefined) {
        throw new Error(`no frame case ${name}`);
    }
    return found;
};

const main_client = (): BootstrapClient =>
    new BootstrapClient({
        session_id: SESSION_ID,
        code: string_field(srp_case("main"), "code_ascii"),
        random_secret: scripted([hex_field(srp_case("main"), "a_hex")])
    });

describe("class 12 frames, byte for byte", () => {
    for (const entry of frame_cases) {
        const name = string_field(entry, "name");
        it(`${name}: fragmenting the message gives the frames, and reassembling them gives the message`, () => {
            const kind = number_field(field_of(constants, "kinds"), string_field(entry, "kind"));
            const message = hex_field(entry, "message_hex");
            expect(message.length).toBe(number_field(entry, "message_length"));
            const frames = fragment_message(kind, SESSION_ID, number_field(entry, "seq"), message);
            expect(hex_list(frames)).toStrictEqual(as_array(field_of(entry, "frames_hex")));
            const reassembler = new Reassembler();
            let complete = null;
            for (const frame of hexes(field_of(entry, "frames_hex"))) {
                expect(frame_fault(frame)).toBeNull();
                complete = reassembler.add(frame) ?? complete;
            }
            expect(complete !== null && hex_from_bytes(complete.message)).toBe(string_field(entry, "message_hex"));
        });
    }

    it("reads DISCOVERY's fields and visual identifier", () => {
        const with_rev = parse_discovery(hexes(field_of(frame_case("discovery_at_window_open"), "frames_hex"))[0] as Uint8Array);
        expect(with_rev).toMatchObject({
            ok: true,
            discovery: {
                major: 1,
                minor: 0,
                suite: SUITE_SRP6A_3072_SHA512,
                device_role: 3,
                window_seconds_left: 120,
                capabilities: 0,
                hw_rev: "waveshare-amoled-1.43",
                visual_identifier: "5B77"
            }
        });
        const without = parse_discovery(hexes(field_of(frame_case("discovery_no_hw_rev"), "frames_hex"))[0] as Uint8Array);
        expect(without).toMatchObject({ ok: true, discovery: { hw_rev: "", window_seconds_left: 7 } });
    });

    it("reads every PAKE_REJECT's reason and attempts left", () => {
        const expected: [string, number, number][] = [
            ["pake_reject_wrong_proof", REJECT_REASON.WRONG_PROOF, 2],
            ["pake_reject_locked_out", REJECT_REASON.LOCKED_OUT, 0],
            ["pake_reject_unsupported_suite", REJECT_REASON.UNSUPPORTED_SUITE, 3],
            ["pake_reject_bad_state", REJECT_REASON.BAD_STATE, 3],
            ["pake_reject_bad_public_value", REJECT_REASON.BAD_PUBLIC_VALUE, 3]
        ];
        for (const [name, reason, attempts_left] of expected) {
            expect(parse_reject(hex_field(frame_case(name), "message_hex")), name).toStrictEqual({ reason, attempts_left });
        }
    });

    it("the Console's client builds pake_start and pake_proof, and accepts pake_challenge and pake_confirm", () => {
        const client = main_client();
        expect(hex_list(frames_of(client.start()))).toStrictEqual(as_array(field_of(frame_case("pake_start"), "frames_hex")));
        expect(feed(client, hexes(field_of(frame_case("pake_challenge"), "frames_hex")))).toStrictEqual({ kind: "challenge" });
        expect(hex_list(frames_of(client.prove()))).toStrictEqual(as_array(field_of(frame_case("pake_proof"), "frames_hex")));
        expect(feed(client, hexes(field_of(frame_case("pake_confirm"), "frames_hex")))).toStrictEqual({ kind: "confirmed" });
        const want = keys_of_case("main");
        expect(hex_from_bytes(client.session_keys?.k_c2d ?? new Uint8Array(0))).toBe(hex_from_bytes(want.k_c2d));
        expect(hex_from_bytes(client.session_keys?.k_d2c ?? new Uint8Array(0))).toBe(hex_from_bytes(want.k_d2c));
    });

    it("the Console's client proves for the 383-byte B, which arrives padded to 384", () => {
        const entry = srp_case("b_min_383_bytes");
        const client = new BootstrapClient({
            session_id: SESSION_ID,
            code: string_field(entry, "code_ascii"),
            random_secret: scripted([hex_field(entry, "a_hex")])
        });
        frames_of(client.start());
        const challenge = frame_case("pake_challenge_b_min_383_bytes");
        expect(hex_from_bytes(hex_field(challenge, "message_hex").slice(16))).toBe(string_field(entry, "B_hex"));
        expect(feed(client, hexes(field_of(challenge, "frames_hex")))).toStrictEqual({ kind: "challenge" });
        const proof = frames_of(client.prove());
        expect(hex_from_bytes(proof[0]?.slice(BOOTSTRAP_HEADER_SIZE) ?? new Uint8Array(0))).toBe(string_field(entry, "M1_hex"));
    });
});

// --- sealed records -----------------------------------------------------------------------------

describe("class 12 sealed records", () => {
    const sealed = field_of(file, "sealed");
    const keys = keys_of_case(string_field(sealed, "keys_from_srp_case"));

    for (const entry of as_array(field_of(sealed, "cases"))) {
        const name = string_field(entry, "name");
        it(`${name}: sealing gives sealed_hex and its frames, and opening gives inner_hex`, () => {
            const outbound = string_field(entry, "direction") === "console_to_device";
            expect(string_field(entry, "key")).toBe(outbound ? "k_c2d" : "k_d2c");
            const key = outbound ? keys.k_c2d : keys.k_d2c;
            const direction = outbound ? RECORD_DIRECTION.CONSOLE_TO_DEVICE : RECORD_DIRECTION.DEVICE_TO_CONSOLE;
            const seq = number_field(entry, "seq");
            const aad = record_aad(SESSION_ID, seq);
            expect(hex_from_bytes(record_nonce(direction, seq))).toBe(string_field(entry, "nonce_hex"));
            expect(hex_from_bytes(aad)).toBe(string_field(entry, "aad_hex"));
            const inner = hex_field(entry, "inner_hex");
            const record = seal_record(key, direction, aad, seq, inner);
            expect(hex_from_bytes(record)).toBe(string_field(entry, "sealed_hex"));
            expect(hex_list(fragment_message(BOOTSTRAP_KIND.SEALED, SESSION_ID, seq, record))).toStrictEqual(
                as_array(field_of(entry, "frames_hex"))
            );
            expect(hex_from_bytes(open_record(key, direction, aad, seq, record) ?? new Uint8Array(0))).toBe(hex_from_bytes(inner));
            // The other direction's key, or the other direction's nonce, does not open it.
            const other_key = outbound ? keys.k_d2c : keys.k_c2d;
            const other_direction = outbound ? RECORD_DIRECTION.DEVICE_TO_CONSOLE : RECORD_DIRECTION.CONSOLE_TO_DEVICE;
            expect(open_record(other_key, direction, aad, seq, record)).toBeNull();
            expect(open_record(key, other_direction, aad, seq, record)).toBeNull();
            expect(open_record(key, direction, aad, seq + 1, record)).toBeNull();
        });

        if (has_field(entry, "usb_payload")) {
            it(`${name}: carries one docs/17 record without its CRC`, () => {
                const inner = parse_inner(hex_field(entry, "inner_hex"));
                expect(inner?.inner_type).toBe(INNER_TYPE.PRODUCT_RECORD);
                const record = inner?.body ?? new Uint8Array(0);
                const header = read_header(record);
                const payload = record.slice(16);
                expect(hex_from_bytes(payload)).toBe(string_field(field_of(entry, "usb_payload"), "payload_hex"));
                expect(header.payload_length).toBe(payload.length);
                expect(header.message_type).toBe(MESSAGE_TYPE.WRITE_PROVISION_CHUNK);
                const outbound = string_field(entry, "direction") === "console_to_device";
                expect(header.flags).toBe(outbound ? FLAG_REQUEST : FLAG_RESPONSE);
            });
        }
    }

    it("product_record_hello_request is a payload-free Hello request", () => {
        const entry = as_array(field_of(sealed, "cases")).find((candidate) => string_field(candidate, "name") === "product_record_hello_request");
        const inner = parse_inner(hex_field(entry ?? null, "inner_hex"));
        const header = read_header(inner?.body ?? new Uint8Array(16));
        expect([inner?.inner_type, header.message_type, header.flags, header.request_id, header.payload_length]).toStrictEqual([
            INNER_TYPE.PRODUCT_RECORD,
            MESSAGE_TYPE.HELLO,
            FLAG_REQUEST,
            1,
            0
        ]);
    });
});

// --- fragmentation ----------------------------------------------------------------------------------

describe("class 12 fragmentation", () => {
    const fragmentation = field_of(file, "fragmentation");

    for (const entry of as_array(field_of(fragmentation, "sender"))) {
        const length = number_field(entry, "message_length");
        it(`a message of ${length} bytes`, () => {
            const frames_hex = field_of(entry, "frames_hex");
            const total = field_of(entry, "frag_total");
            if (total === null) {
                expect(() => fragment_message(BOOTSTRAP_KIND.SEALED, SESSION_ID, 7, new Uint8Array(length))).toThrow(RangeError);
                return;
            }
            const message =
                frames_hex === null
                    ? Uint8Array.from({ length }, (_, index) => index % 251)
                    : Uint8Array.from(hexes(frames_hex).flatMap((frame) => Array.from(frame.slice(BOOTSTRAP_HEADER_SIZE))));
            const frames = fragment_message(BOOTSTRAP_KIND.SEALED, SESSION_ID, 7, message);
            expect(frames.length).toBe(as_number(total));
            expect(frames.map((frame) => frame.length - BOOTSTRAP_HEADER_SIZE)).toStrictEqual(as_array(field_of(entry, "fragment_lengths")));
            frames.forEach((frame, index) => {
                expect(read_frame_header(frame)).toMatchObject({ frag_index: index, frag_total: frames.length, seq: 7 });
                expect(frame_fault(frame)).toBeNull();
            });
            if (frames_hex !== null) {
                expect(hex_list(frames)).toStrictEqual(as_array(frames_hex));
            }
        });
    }

    it("refuses an empty message", () => {
        expect(() => fragment_message(BOOTSTRAP_KIND.SEALED, SESSION_ID, 7, new Uint8Array(0))).toThrow(RangeError);
    });

    for (const entry of as_array(field_of(fragmentation, "reassembly"))) {
        it(`reassembly: ${string_field(entry, "name")}`, () => {
            const reassembler = new Reassembler();
            let complete: Uint8Array | null = null;
            for (const frame of hexes(field_of(entry, "frames_hex"))) {
                expect(frame_fault(frame)).toBeNull();
                complete = reassembler.add(frame)?.message ?? complete;
            }
            const want = field_of(entry, "message_hex");
            expect(complete === null ? null : hex_from_bytes(complete)).toBe(want === null ? null : as_string(want));
        });
    }

    for (const entry of as_array(field_of(fragmentation, "malformed"))) {
        it(`malformed: ${string_field(entry, "name")} is dropped, by the Console too`, () => {
            const frame = hex_field(entry, "frame_hex");
            expect(frame_fault(frame)).not.toBeNull();
            expect(main_client().receive(frame)).toStrictEqual({ kind: "ignored", why: IGNORED.MALFORMED });
        });
    }
});

// --- scenarios ------------------------------------------------------------------------------------

/** 0x7F, an inner type C does not know, then six opaque bytes: the scenarios' sealed request. */
const UNSUPPORTED_INNER = Uint8Array.from([0x7f, ...Buffer.from("opaque", "ascii")]);

type Action =
    | { build: "start" | "prove" | "retransmit" }
    | { build: "seal"; inner: Uint8Array }
    /** Frames no genuine Console request produces: injected, tampered, or from a test client. */
    | { build: "none" }
    /** A request the Console refuses to make here. */
    | { build: "refused"; call: "start" | "prove" | "seal"; refusal: ClientRefusalValue };

type Expectation =
    | { event: "challenge" | "confirmed" }
    | { event: "rejected"; reason: number; attempts_left: number }
    | { event: "sealed"; error: number }
    | { event: "ignored"; why: IgnoredValue }
    /** C sends nothing. */
    | { event: "nothing" };

interface Plan {
    action: Action;
    /** False: the out frames are lost on the way back, so the Console will retransmit. */
    deliver: boolean;
    expect: Expectation;
}

const START: Action = { build: "start" };
const PROVE: Action = { build: "prove" };
const RETRANSMIT: Action = { build: "retransmit" };
const SEAL_UNSUPPORTED: Action = { build: "seal", inner: UNSUPPORTED_INNER };
const NOT_CONSOLE: Action = { build: "none" };

const plan = (action: Action, expectation: Expectation, deliver = true): Plan => ({ action, deliver, expect: expectation });
const CHALLENGE: Expectation = { event: "challenge" };
const CONFIRMED: Expectation = { event: "confirmed" };
const NOTHING: Expectation = { event: "nothing" };
const ERROR_1: Expectation = { event: "sealed", error: INNER_ERROR.UNSUPPORTED_INNER_TYPE };
const UNSOLICITED: Expectation = { event: "ignored", why: IGNORED.UNSOLICITED };
const LOST: Expectation = { event: "nothing" };

const WRONG_CODE = string_field(field_of(srp, "wrong_code"), "typed_code_ascii");

interface ScenarioPlan {
    code?: string;
    first_seq?: number;
    steps: Record<string, Plan>;
}

/** The Console's role in each scenario, step by step. Every step of the file must be here. */
const SCENARIOS: Readonly<Record<string, ScenarioPlan>> = {
    handshake_then_sealed_records: {
        steps: {
            pake_start: plan(START, CHALLENGE),
            pake_proof: plan(PROVE, CONFIRMED),
            sealed_unknown_inner_type: plan(SEAL_UNSUPPORTED, ERROR_1),
            sealed_empty_inner: plan({ build: "seal", inner: new Uint8Array(0) }, { event: "sealed", error: INNER_ERROR.MALFORMED_INNER })
        }
    },
    retransmissions_are_answered_from_the_cache: {
        steps: {
            pake_start: plan(START, LOST, false),
            pake_start_repeated: plan(RETRANSMIT, CHALLENGE),
            pake_proof: plan(PROVE, LOST, false),
            pake_proof_repeated: plan(RETRANSMIT, CONFIRMED),
            sealed: plan(SEAL_UNSUPPORTED, LOST, false),
            sealed_repeated: plan(RETRANSMIT, ERROR_1)
        }
    },
    seq_outside_the_lockstep_is_dropped: {
        steps: {
            seq_0_dropped: plan(NOT_CONSOLE, NOTHING),
            seq_2_while_expecting_1_dropped: plan(NOT_CONSOLE, NOTHING),
            pake_start: plan(START, CHALLENGE),
            seq_3_while_expecting_2_dropped: plan(NOT_CONSOLE, NOTHING),
            pake_proof: plan(PROVE, CONFIRMED)
        }
    },
    a_sealed_record_that_fails_authentication_is_dropped: {
        steps: {
            pake_start: plan(START, CHALLENGE),
            pake_proof: plan(PROVE, CONFIRMED),
            sealed_seq_3_tag_bit_flipped: plan(NOT_CONSOLE, NOTHING),
            sealed_seq_3_minor_changed_in_aad: plan(NOT_CONSOLE, NOTHING),
            sealed_seq_3_genuine: plan(SEAL_UNSUPPORTED, ERROR_1)
        }
    },
    three_wrong_proofs_close_the_window: {
        code: WRONG_CODE,
        steps: {
            pake_start_attempt_1: plan(START, CHALLENGE),
            pake_proof_wrong_code_attempt_1: plan(PROVE, { event: "rejected", reason: REJECT_REASON.WRONG_PROOF, attempts_left: 2 }),
            pake_start_attempt_2: plan(START, CHALLENGE),
            pake_proof_wrong_code_attempt_2: plan(PROVE, { event: "rejected", reason: REJECT_REASON.WRONG_PROOF, attempts_left: 1 }),
            pake_start_attempt_3: plan(START, CHALLENGE),
            pake_proof_wrong_code_attempt_3: plan(PROVE, { event: "rejected", reason: REJECT_REASON.LOCKED_OUT, attempts_left: 0 }),
            pake_start_after_lockout_dropped: plan({ build: "refused", call: "start", refusal: CLIENT_REFUSAL.WRONG_PHASE }, NOTHING)
        }
    },
    messages_out_of_state_draw_bad_state: {
        first_seq: 3,
        steps: {
            pake_proof_without_start: plan({ build: "refused", call: "prove", refusal: CLIENT_REFUSAL.WRONG_PHASE }, UNSOLICITED),
            sealed_before_confirm: plan({ build: "refused", call: "seal", refusal: CLIENT_REFUSAL.WRONG_PHASE }, UNSOLICITED),
            pake_start: plan(START, CHALLENGE),
            pake_proof: plan(PROVE, CONFIRMED),
            pake_start_after_confirm: plan({ build: "refused", call: "start", refusal: CLIENT_REFUSAL.WRONG_PHASE }, UNSOLICITED),
            pake_proof_after_confirm: plan({ build: "refused", call: "prove", refusal: CLIENT_REFUSAL.WRONG_PHASE }, UNSOLICITED)
        }
    },
    pake_start_is_rate_limited: {
        steps: {
            pake_start_1: plan(START, CHALLENGE),
            pake_start_2: plan(START, CHALLENGE),
            pake_start_3_dropped: plan(START, NOTHING),
            pake_start_3_retransmitted: plan(RETRANSMIT, CHALLENGE)
        }
    },
    the_window_closes_at_120_s: {
        steps: {
            pake_start_at_119_999_ms: plan(START, LOST, false),
            pake_start_repeated_at_120_000_ms_dropped: plan(RETRANSMIT, NOTHING)
        }
    },
    the_transaction_closes_300_s_after_confirm: {
        steps: {
            pake_start: plan(START, CHALLENGE),
            pake_proof: plan(PROVE, CONFIRMED),
            sealed_at_confirm_plus_299_999_ms: plan(SEAL_UNSUPPORTED, ERROR_1),
            sealed_at_confirm_plus_300_000_ms_dropped: plan(SEAL_UNSUPPORTED, NOTHING)
        }
    },
    versions_and_unknown_values: {
        steps: {
            first_byte_0xa7_dropped: plan(NOT_CONSOLE, NOTHING),
            major_2_dropped: plan(NOT_CONSOLE, NOTHING),
            unknown_kind_0x30_ignored: plan(NOT_CONSOLE, NOTHING),
            unknown_suite_rejected: plan(NOT_CONSOLE, UNSOLICITED),
            minor_1_with_two_trailing_bytes_accepted: plan(NOT_CONSOLE, UNSOLICITED)
        }
    },
    public_values_outside_the_group_are_refused: {
        first_seq: 5,
        steps: {
            a_zero: plan(NOT_CONSOLE, UNSOLICITED),
            a_equal_to_n: plan(NOT_CONSOLE, UNSOLICITED),
            a_above_n: plan(NOT_CONSOLE, UNSOLICITED),
            a_383_bytes: plan(NOT_CONSOLE, UNSOLICITED),
            other_session_id_dropped: plan(NOT_CONSOLE, NOTHING),
            valid_start: plan(START, CHALLENGE)
        }
    },
    after_confirm_only_the_confirming_mac_is_heard: {
        steps: {
            pake_start: plan(START, CHALLENGE),
            pake_proof: plan(PROVE, CONFIRMED),
            sealed_from_another_mac_dropped: plan(SEAL_UNSUPPORTED, NOTHING),
            sealed_from_the_confirming_mac: plan(RETRANSMIT, ERROR_1)
        }
    }
};

const run_action = (client: BootstrapClient, action: Action): ClientSend | null => {
    switch (action.build) {
        case "start":
            return client.start();
        case "prove":
            return client.prove();
        case "retransmit":
            return client.retransmit();
        case "seal":
            return client.seal(action.inner);
        case "refused": {
            const result = action.call === "start" ? client.start() : action.call === "prove" ? client.prove() : client.seal(UNSUPPORTED_INNER);
            expect(result).toStrictEqual({ ok: false, refusal: action.refusal });
            return null;
        }
        case "none":
            return null;
    }
};

const check_event = (label: string, event: ClientEvent, expectation: Expectation): void => {
    switch (expectation.event) {
        case "nothing":
            throw new Error(`${label}: C answered, and the plan says it sends nothing`);
        case "sealed": {
            expect(event.kind, label).toBe("sealed");
            const inner = event.kind === "sealed" ? parse_inner(event.inner) : null;
            expect(inner === null ? null : inner_error_code(inner), label).toBe(expectation.error);
            return;
        }
        case "rejected":
            expect(event, label).toStrictEqual({ kind: "rejected", reason: expectation.reason, attempts_left: expectation.attempts_left });
            return;
        case "ignored":
            expect(event, label).toStrictEqual({ kind: "ignored", why: expectation.why });
            return;
        default:
            expect(event, label).toStrictEqual({ kind: expectation.event });
    }
};

describe("class 12 scenarios: the Console's role", () => {
    const scenarios = as_array(field_of(file, "scenarios"));

    it("has a plan for every scenario and every step, and no plan for one that does not exist", () => {
        expect(scenarios.map((scenario) => string_field(scenario, "name")).sort()).toStrictEqual(Object.keys(SCENARIOS).sort());
        for (const scenario of scenarios) {
            const planned = SCENARIOS[string_field(scenario, "name")] as ScenarioPlan;
            const names = as_array(field_of(scenario, "steps")).map((step) => string_field(step, "step"));
            expect(names.sort(), string_field(scenario, "name")).toStrictEqual(Object.keys(planned.steps).sort());
        }
    });

    for (const scenario of scenarios) {
        const name = string_field(scenario, "name");
        it(name, () => {
            const planned = SCENARIOS[name] as ScenarioPlan;
            const device = field_of(scenario, "device");
            const session_id = hex_field(device, "session_id_hex");
            const client = new BootstrapClient({
                session_id,
                code: planned.code ?? string_field(device, "code_ascii"),
                random_secret: scripted(hexes(field_of(field_of(scenario, "console"), "a_draws_hex"))),
                ...(planned.first_seq === undefined ? {} : { first_seq: planned.first_seq })
            });
            for (const step of as_array(field_of(scenario, "steps"))) {
                const step_name = string_field(step, "step");
                const label = `${name}/${step_name}`;
                const step_plan = planned.steps[step_name] as Plan;
                const sent = run_action(client, step_plan.action);
                if (sent !== null) {
                    expect(sent.ok ? "sent" : sent.refusal, label).toBe("sent");
                    expect(hex_list(frames_of(sent)), `${label}: the Console builds exactly the in frames`).toStrictEqual(
                        as_array(field_of(step, "in"))
                    );
                }
                const out = hexes(field_of(step, "out"));
                if (step_plan.expect.event === "nothing") {
                    if (step_plan.deliver) {
                        expect(out.length, `${label}: C sends nothing`).toBe(0);
                    }
                    continue;
                }
                expect(out.length, `${label}: C answers`).toBeGreaterThan(0);
                check_event(label, feed(client, out), step_plan.expect);
            }
        });
    }

    it("builds the frames of most steps itself: the plans are not vacuous", () => {
        const plans = Object.values(SCENARIOS).flatMap((planned) => Object.values(planned.steps));
        const built = plans.filter((entry) => entry.action.build !== "none" && entry.action.build !== "refused");
        expect(built.length).toBeGreaterThanOrEqual(30);
        expect(plans.filter((entry) => entry.action.build === "refused").length).toBeGreaterThanOrEqual(5);
    });

    it("leaves the client in the phase each scenario ends in", () => {
        const final_phase = (name: string): string => {
            const scenario = scenarios.find((candidate) => string_field(candidate, "name") === name) ?? null;
            const planned = SCENARIOS[name] as ScenarioPlan;
            const client = new BootstrapClient({
                session_id: hex_field(field_of(scenario, "device"), "session_id_hex"),
                code: planned.code ?? string_field(field_of(scenario, "device"), "code_ascii"),
                random_secret: scripted(hexes(field_of(field_of(scenario, "console"), "a_draws_hex"))),
                ...(planned.first_seq === undefined ? {} : { first_seq: planned.first_seq })
            });
            for (const step of as_array(field_of(scenario, "steps"))) {
                const step_plan = planned.steps[string_field(step, "step")] as Plan;
                run_action(client, step_plan.action);
                if (step_plan.deliver) {
                    feed(client, hexes(field_of(step, "out")));
                }
            }
            return client.phase;
        };
        expect(final_phase("three_wrong_proofs_close_the_window")).toBe(CLIENT_PHASE.LOCKED_OUT);
        expect(final_phase("handshake_then_sealed_records")).toBe(CLIENT_PHASE.CONFIRMED);
        expect(final_phase("pake_start_is_rate_limited")).toBe(CLIENT_PHASE.CHALLENGED);
    });
});

// --- the requester's own refusals ----------------------------------------------------------------

const confirmed_challenge_frames = (): Uint8Array[] => hexes(field_of(frame_case("pake_challenge"), "frames_hex"));

describe("class 12 requester cases", () => {
    const cases = as_array(field_of(file, "requester"));

    it("names exactly the cases this runner plays", () => {
        expect(cases.map((entry) => string_field(entry, "name")).sort()).toStrictEqual(
            [
                "b_above_n",
                "b_equal_to_n",
                "b_zero",
                "discovery_major_2",
                "discovery_minor_1_with_trailing_bytes",
                "m2_wrong",
                "response_for_another_seq"
            ].sort()
        );
    });

    for (const entry of cases) {
        const name = string_field(entry, "name");
        it(`${name}: ${string_field(entry, "expect")}`, () => {
            if (has_field(entry, "challenge_message_hex")) {
                const client = main_client();
                frames_of(client.start());
                const frames = fragment_message(BOOTSTRAP_KIND.PAKE_CHALLENGE, SESSION_ID, 1, hex_field(entry, "challenge_message_hex"));
                expect(feed(client, frames)).toStrictEqual({ kind: "aborted", reason: CLIENT_ABORT.B_OUT_OF_RANGE });
                expect(client.phase).toBe(CLIENT_PHASE.FAILED);
                expect(client.prove()).toStrictEqual({ ok: false, refusal: CLIENT_REFUSAL.WRONG_PHASE });
                return;
            }
            if (has_field(entry, "confirm_message_hex")) {
                const client = main_client();
                frames_of(client.start());
                expect(feed(client, confirmed_challenge_frames())).toStrictEqual({ kind: "challenge" });
                frames_of(client.prove());
                const frames = fragment_message(BOOTSTRAP_KIND.PAKE_CONFIRM, SESSION_ID, 2, hex_field(entry, "confirm_message_hex"));
                expect(feed(client, frames)).toStrictEqual({ kind: "aborted", reason: CLIENT_ABORT.M2_MISMATCH });
                expect(client.session_keys).toBeNull();
                expect(client.phase).toBe(CLIENT_PHASE.FAILED);
                return;
            }
            if (name === "response_for_another_seq") {
                const client = main_client();
                frames_of(client.start());
                feed(client, confirmed_challenge_frames());
                frames_of(client.prove());
                expect(client.outstanding_seq).toBe(number_field(entry, "outstanding_seq"));
                expect(client.receive(hex_field(entry, "frame_hex"))).toStrictEqual({ kind: "ignored", why: IGNORED.OTHER_SEQ });
                expect(client.outstanding_seq).toBe(number_field(entry, "outstanding_seq"));
                expect(client.session_keys).toBeNull();
                return;
            }
            const parsed = parse_discovery(hex_field(entry, "frame_hex"));
            if (name === "discovery_major_2") {
                expect(parsed).toStrictEqual({ ok: false, fault: DISCOVERY_FAULT.INCOMPATIBLE_MAJOR });
            } else {
                expect(parsed).toMatchObject({ ok: true, discovery: { major: 1, minor: 1, hw_rev: "waveshare-amoled-1.43" } });
            }
        });
    }
});

// --- the client's own rules ---------------------------------------------------------------------

const handshake = (): BootstrapClient => {
    const client = main_client();
    frames_of(client.start());
    feed(client, confirmed_challenge_frames());
    frames_of(client.prove());
    feed(client, hexes(field_of(frame_case("pake_confirm"), "frames_hex")));
    expect(client.phase).toBe(CLIENT_PHASE.CONFIRMED);
    return client;
};

describe("class 12 client rules", () => {
    it("retransmits a request at most eight sends in all, then fails explicitly", () => {
        const client = main_client();
        const first = hex_list(frames_of(client.start()));
        for (let send = 2; send <= MAX_SENDS; send += 1) {
            expect(hex_list(frames_of(client.retransmit()))).toStrictEqual(first);
            expect(client.sends).toBe(send);
        }
        expect(client.retransmit()).toStrictEqual({ ok: false, refusal: CLIENT_REFUSAL.SENDS_EXHAUSTED });
        expect(client.phase).toBe(CLIENT_PHASE.FAILED);
    });

    it("waits 250 ms, then doubles to 1 s, between sends", () => {
        expect([1, 2, 3, 4, 5, 6, 7].map(retransmit_delay_ms)).toStrictEqual([250, 500, 1000, 1000, 1000, 1000, 1000]);
        expect(retransmit_delay_ms(MAX_SENDS)).toBeNull();
    });

    it("keeps one request outstanding, and takes a new seq for each new request", () => {
        const client = main_client();
        expect(frames_of(client.start()).length).toBe(2);
        expect(client.start()).toStrictEqual({ ok: false, refusal: CLIENT_REFUSAL.OUTSTANDING });
        feed(client, confirmed_challenge_frames());
        const proof = client.prove();
        expect(proof.ok && proof.seq).toBe(2);
    });

    it("allows three starts per typed code, and three more only when the operator types again", () => {
        const draws = Array.from({ length: 4 }, (_, index) => new Uint8Array(32).fill(index + 1));
        const client = new BootstrapClient({ session_id: SESSION_ID, code: "12345678", random_secret: scripted(draws) });
        for (let start = 0; start < MAX_STARTS_PER_CODE; start += 1) {
            frames_of(client.start());
            feed(client, fragment_message(BOOTSTRAP_KIND.PAKE_REJECT, SESSION_ID, start + 1, Uint8Array.of(REJECT_REASON.WRONG_PROOF, 2)));
        }
        expect(client.start()).toStrictEqual({ ok: false, refusal: CLIENT_REFUSAL.STARTS_EXHAUSTED });
        expect(client.retype("87654321")).toBeNull();
        expect(client.start().ok).toBe(true);
    });

    it("drops a sealed answer whose tag does not verify, and keeps waiting for the genuine one", () => {
        const client = handshake();
        const sent = client.seal(UNSUPPORTED_INNER);
        const seq = sent.ok ? sent.seq : 0;
        const keys = keys_of_case("main");
        const answer = seal_record(keys.k_d2c, RECORD_DIRECTION.DEVICE_TO_CONSOLE, record_aad(SESSION_ID, seq), seq, Uint8Array.of(0, 1, 0));
        const forged = Uint8Array.from(answer);
        forged[0] = (forged[0] as number) ^ 0x01;
        expect(feed(client, fragment_message(BOOTSTRAP_KIND.SEALED, SESSION_ID, seq, forged))).toStrictEqual({
            kind: "ignored",
            why: IGNORED.AUTH_FAILED
        });
        expect(client.outstanding_seq).toBe(seq);
        // C's own request direction does not open as an answer: it is sealed under k_c2d.
        const reflected = seal_record(keys.k_c2d, RECORD_DIRECTION.CONSOLE_TO_DEVICE, record_aad(SESSION_ID, seq), seq, Uint8Array.of(0, 1, 0));
        expect(feed(client, fragment_message(BOOTSTRAP_KIND.SEALED, SESSION_ID, seq, reflected)).kind).toBe("ignored");
        expect(feed(client, fragment_message(BOOTSTRAP_KIND.SEALED, SESSION_ID, seq, answer))).toMatchObject({ kind: "sealed" });
        expect(client.outstanding_seq).toBeNull();
    });

    it("ignores frames of another session or another major, and answers of the wrong kind", () => {
        const client = main_client();
        frames_of(client.start());
        const other_session = fragment_message(BOOTSTRAP_KIND.PAKE_REJECT, Uint8Array.of(1, 2, 3, 4, 5, 6, 7, 8), 1, Uint8Array.of(4, 3));
        expect(client.receive(other_session[0] as Uint8Array)).toStrictEqual({ kind: "ignored", why: IGNORED.OTHER_SESSION });
        const major_2 = fragment_message(BOOTSTRAP_KIND.PAKE_REJECT, SESSION_ID, 1, Uint8Array.of(4, 3), { major: 2 });
        expect(client.receive(major_2[0] as Uint8Array)).toStrictEqual({ kind: "ignored", why: IGNORED.MAJOR });
        const confirm = fragment_message(BOOTSTRAP_KIND.PAKE_CONFIRM, SESSION_ID, 1, new Uint8Array(64));
        expect(client.receive(confirm[0] as Uint8Array)).toStrictEqual({ kind: "ignored", why: IGNORED.UNEXPECTED_KIND });
        expect(client.outstanding_seq).toBe(1);
    });

    it("never wraps seq: a session that reaches 0xFFFF ends", () => {
        const client = new BootstrapClient({
            session_id: SESSION_ID,
            code: "12345678",
            random_secret: scripted([new Uint8Array(32).fill(7), new Uint8Array(32).fill(8)]),
            first_seq: 0xffff
        });
        const last = client.start();
        expect(last.ok && last.seq).toBe(0xffff);
        feed(client, fragment_message(BOOTSTRAP_KIND.PAKE_REJECT, SESSION_ID, 0xffff, Uint8Array.of(REJECT_REASON.WRONG_PROOF, 2)));
        expect(client.start()).toStrictEqual({ ok: false, refusal: CLIENT_REFUSAL.SEQ_EXHAUSTED });
        expect(client.phase).toBe(CLIENT_PHASE.FAILED);
    });

    it("refuses an inner message over 2324 bytes, and erases its keys at close", () => {
        const client = handshake();
        expect(client.seal(new Uint8Array(2325))).toStrictEqual({ ok: false, refusal: CLIENT_REFUSAL.INNER_TOO_LARGE });
        const sealed = client.seal(new Uint8Array(2324));
        expect(sealed.ok && sealed.frames.length).toBe(BOOTSTRAP_MAX_FRAGMENTS);
        const keys = client.session_keys;
        client.close();
        expect(client.session_keys).toBeNull();
        expect(keys?.k_c2d.every((value) => value === 0)).toBe(true);
        expect(client.phase).toBe(CLIENT_PHASE.CLOSED);
    });

    it("refuses a malformed DISCOVERY: a long hw_rev, a window over 120 s, a non-printable byte", () => {
        const good = hexes(field_of(frame_case("discovery_no_hw_rev"), "frames_hex"))[0] as Uint8Array;
        const long_rev = Uint8Array.from(good);
        long_rev[19] = 25;
        const long_window = Uint8Array.from(good);
        long_window[18] = 121;
        const with_rev = hexes(field_of(frame_case("discovery_at_window_open"), "frames_hex"))[0] as Uint8Array;
        const control = Uint8Array.from(with_rev);
        control[24] = 0x07;
        for (const frame of [long_rev, long_window, control]) {
            expect(parse_discovery(frame)).toStrictEqual({ ok: false, fault: DISCOVERY_FAULT.MALFORMED });
        }
    });
});
