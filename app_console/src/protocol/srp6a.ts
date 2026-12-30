// SRP6a, the Console's side of the V1 provisioning PAKE (D-096): a transcription of ESP-IDF's
// reference client `tools/esp_prov/security/srp6a.py` (v5.5.5) for RFC 5054's 3072-bit group
// and SHA-512, matching the device's `esp_srp.c` byte for byte.
//
// `docs/14-wire-format.md` § SRP6a, matching ESP-IDF v5.5.5 `esp_srp.c` byte for byte is
// normative, and vector class 12's SRP section pins it. Where the reference client and that
// section differ, the section wins, and each difference is one D-096 names or the section states:
//
//   - **The salt is used as its 16 bytes,** never as an integer. `srp6a.py` hashes
//     `long_to_bytes(s)`, which drops a leading zero byte; `esp_srp.c` hashes all 16.
//   - **A is always its 384 bytes,** in u, M1 and M2. `esp_srp.c` hashes A as received, so
//     the client need not re-roll `a` until A has no leading zero, as `srp6a.py` does.
//   - **`a` is the 32 drawn bytes as they are.** `srp6a.py` also sets the top bit; the section
//     asks for at least 256 random bits, and the vector's scripted `a` has the top bit clear.
//   - **B must lie in [1, N − 1],** not only be nonzero mod N, and **M2 is compared in
//     constant time.**
//
// The two `esp_srp.c` quirks are kept on purpose: K hashes S with no leading zero byte, and M1
// hashes B with no leading zero byte (B_min) while u hashes both A and B padded to 384 bytes.
//
// BigInt arithmetic is not constant time. The secrets here are a one-use exponent and a
// one-window code on the operator's own machine; the radio sees only A, M1 and sealed records.

import { createHash, timingSafeEqual } from "node:crypto";

export const SRP_N_HEX =
    "ffffffffffffffffc90fdaa22168c234c4c6628b80dc1cd129024e088a67cc74020bbea63b139b22514a08798e3404dd" +
    "ef9519b3cd3a431b302b0a6df25f14374fe1356d6d51c245e485b576625e7ec6f44c42e9a637ed6b0bff5cb6f406b7ed" +
    "ee386bfb5a899fa5ae9f24117c4b1fe649286651ece45b3dc2007cb8a163bf0598da48361c55d39a69163fa8fd24cf5f" +
    "83655d23dca3ad961c62f356208552bb9ed529077096966d670c354e4abc9804f1746c08ca18217c32905e462e36ce3b" +
    "e39e772c180e86039b2783a2ec07a28fb5c55df06f4c52c9de2bcbf6955817183995497cea956ae515d2261898fa0510" +
    "15728e5a8aaac42dad33170d04507a33a85521abdf1cba64ecfb850458dbef0a8aea71575d060c7db3970f85a6e1e4c7" +
    "abf5ae8cdb0933d71e8c94e04a25619dcee3d2261ad2ee6bf12ffa06d98a0864d87602733ec86a64521f2b18177b200c" +
    "bbe117577a615d6c770988c0bad946e208e24fa074e5ab3143db5bfce0fd108e4b82d120a93ad2caffffffffffffffff";

export const SRP_N = BigInt(`0x${SRP_N_HEX}`);
export const SRP_G = 5n;
/** Every padded value is the group's length: 3072 bits. */
export const SRP_LENGTH = 384;
export const SRP_SALT_SIZE = 16;
export const SRP_SECRET_SIZE = 32;
export const SRP_PROOF_SIZE = 64;
/** I, fixed and never transmitted. */
export const SRP_IDENTITY = "OBDuck/pake/v1";
/** P: the eight digits C shows, as ASCII. */
export const SETUP_CODE_PATTERN = /^[0-9]{8}$/;

// --- integers and octet strings ----------------------------------------------------------

export const bytes_to_bigint = (bytes: Uint8Array): bigint => {
    let value = 0n;
    for (const byte of bytes) {
        value = (value << 8n) | BigInt(byte);
    }
    return value;
};

/** Big-endian. Minimal (no leading zero byte, and zero is no bytes) when `length` is omitted. */
export const bigint_to_bytes = (value: bigint, length?: number): Uint8Array => {
    if (value < 0n) {
        throw new RangeError("a negative value has no octet string");
    }
    let hex = value === 0n ? "" : value.toString(16);
    if (hex.length % 2 === 1) {
        hex = `0${hex}`;
    }
    const minimal = Uint8Array.from(Buffer.from(hex, "hex"));
    if (length === undefined) {
        return minimal;
    }
    if (minimal.length > length) {
        throw new RangeError(`the value needs ${minimal.length} bytes, more than ${length}`);
    }
    const out = new Uint8Array(length);
    out.set(minimal, length - minimal.length);
    return out;
};

/** PAD(): left-pads with zeros to 384 bytes. */
export const pad = (bytes: Uint8Array): Uint8Array => {
    if (bytes.length > SRP_LENGTH) {
        throw new RangeError(`PAD() takes at most ${SRP_LENGTH} bytes`);
    }
    const out = new Uint8Array(SRP_LENGTH);
    out.set(bytes, SRP_LENGTH - bytes.length);
    return out;
};

/** Strips leading zero bytes, as `esp_srp.c` does for S and B. */
export const minimal = (bytes: Uint8Array): Uint8Array => {
    let start = 0;
    while (start < bytes.length && bytes[start] === 0) {
        start += 1;
    }
    return bytes.slice(start);
};

export const mod_pow = (base: bigint, exponent: bigint, modulus: bigint): bigint => {
    let result = 1n;
    let square = ((base % modulus) + modulus) % modulus;
    let rest = exponent;
    while (rest > 0n) {
        if ((rest & 1n) === 1n) {
            result = (result * square) % modulus;
        }
        square = (square * square) % modulus;
        rest >>= 1n;
    }
    return result;
};

const sha512 = (...parts: Uint8Array[]): Uint8Array => {
    const hash = createHash("sha512");
    for (const part of parts) {
        hash.update(part);
    }
    return new Uint8Array(hash.digest());
};

const ascii = (text: string): Uint8Array => Uint8Array.from(Buffer.from(text, "ascii"));

// --- the group's constants -------------------------------------------------------------------

const N_BYTES = bigint_to_bytes(SRP_N, SRP_LENGTH);
const G_PADDED = pad(bigint_to_bytes(SRP_G));

/** k = H(PAD(N) ‖ PAD(g)). */
export const SRP_K = bytes_to_bigint(sha512(N_BYTES, G_PADDED));

/** H(N) ⊕ H(PAD(g)), M1's first term. */
const H_N_XOR_H_G: Uint8Array = (() => {
    const hash_n = sha512(N_BYTES);
    const hash_g = sha512(G_PADDED);
    return hash_n.map((value, index) => value ^ (hash_g[index] as number));
})();

const H_I = sha512(ascii(SRP_IDENTITY));

// --- the client's computations ----------------------------------------------------------------

/** x = H(salt ‖ H(I ‖ ":" ‖ P)), with the salt as its 16 bytes. */
export const srp_x = (salt: Uint8Array, code: string, identity: string = SRP_IDENTITY): bigint =>
    bytes_to_bigint(sha512(salt, sha512(ascii(`${identity}:${code}`))));

/** v = g^x mod N. The device's, computed here only to check a vector's anchor. */
export const srp_verifier = (salt: Uint8Array, code: string, identity: string = SRP_IDENTITY): bigint =>
    mod_pow(SRP_G, srp_x(salt, code, identity), SRP_N);

/** A = g^a mod N, as exactly 384 bytes. */
export const srp_client_public = (secret: Uint8Array): Uint8Array =>
    bigint_to_bytes(mod_pow(SRP_G, bytes_to_bigint(secret), SRP_N), SRP_LENGTH);

/** u = H(PAD(A) ‖ PAD(B)). */
export const srp_u = (a_public: Uint8Array, b_public: Uint8Array): bigint =>
    bytes_to_bigint(sha512(pad(minimal(a_public)), pad(minimal(b_public))));

export interface SrpClientProof {
    readonly u: bigint;
    /** S at its minimal length. */
    readonly s_min: Uint8Array;
    /** K = H(S_min). */
    readonly session_key: Uint8Array;
    readonly m1: Uint8Array;
    /** H(A ‖ M1 ‖ K): what C's PAKE_CONFIRM must carry. */
    readonly expected_m2: Uint8Array;
}

export const SRP_ABORT = {
    /** A secret that is not 32 bytes, or a code that is not eight digits. */
    BAD_INPUT: "bad_input",
    /** A salt that is not 16 bytes, or a B that is not 384 bytes. */
    BAD_CHALLENGE: "bad_challenge",
    /** B is not in [1, N − 1]. */
    B_OUT_OF_RANGE: "b_out_of_range",
    /** u = 0. */
    U_ZERO: "u_zero"
} as const;

export type SrpAbortValue = (typeof SRP_ABORT)[keyof typeof SRP_ABORT];

export type SrpChallengeOutcome = { ok: true; proof: SrpClientProof } | { ok: false; abort: SrpAbortValue };

/**
 * The client's answer to `salt ‖ B`: u, S = (B − k·g^x)^(a + u·x) mod N, K, M1 and the M2 it
 * expects. `srp6a.py`'s `process_challenge`, with the differences in this file's header.
 */
export const srp_process_challenge = (
    secret: Uint8Array,
    a_public: Uint8Array,
    salt: Uint8Array,
    b_public: Uint8Array,
    code: string
): SrpChallengeOutcome => {
    if (secret.length !== SRP_SECRET_SIZE || a_public.length !== SRP_LENGTH || !SETUP_CODE_PATTERN.test(code)) {
        return { ok: false, abort: SRP_ABORT.BAD_INPUT };
    }
    if (salt.length !== SRP_SALT_SIZE || b_public.length !== SRP_LENGTH) {
        return { ok: false, abort: SRP_ABORT.BAD_CHALLENGE };
    }
    const b_value = bytes_to_bigint(b_public);
    if (b_value < 1n || b_value >= SRP_N) {
        return { ok: false, abort: SRP_ABORT.B_OUT_OF_RANGE };
    }
    const u = srp_u(a_public, b_public);
    if (u === 0n) {
        return { ok: false, abort: SRP_ABORT.U_ZERO };
    }
    const a = bytes_to_bigint(secret);
    const x = srp_x(salt, code);
    const base = (((b_value - SRP_K * mod_pow(SRP_G, x, SRP_N)) % SRP_N) + SRP_N) % SRP_N;
    const s_min = bigint_to_bytes(mod_pow(base, a + u * x, SRP_N));
    const session_key = sha512(s_min);
    const m1 = sha512(H_N_XOR_H_G, H_I, salt, a_public, minimal(b_public), session_key);
    const expected_m2 = sha512(a_public, m1, session_key);
    return { ok: true, proof: { u, s_min, session_key, m1, expected_m2 } };
};

/** M2 against the expected value, in constant time. */
export const srp_verify_m2 = (expected: Uint8Array, received: Uint8Array): boolean =>
    received.length === expected.length && timingSafeEqual(expected, received);
