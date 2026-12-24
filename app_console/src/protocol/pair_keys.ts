// The pair-root KDF (docs/14-wire-format.md, "MVP/V1 private-fleet pairwise key separation",
// frozen by D-044) — the Console's half of `schema/testvectors/pair_root_kdf_v1.json`.
//
// One 32-byte pair root per peer edge becomes the edge's two directional CTL keys, its native
// ESP-NOW LMK and its two directional join-proof keys, each from its own labelled
// HKDF-Expand over one Extract. Nothing in a production flow calls this yet (V1-B0 groundwork).
//
// The firmware counterpart is `lib_firmware/components/pair_keys`. Both run the same vector.

import { createHash, createHmac, hkdfSync } from "node:crypto";

export const PAIR_ROOT_SIZE = 32;
export const PROJECT_ID_SIZE = 16;
export const DEVICE_ID_SIZE = 16;
export const CTL_KEY_SIZE = 32;
export const ESPNOW_LMK_SIZE = 16;
export const JOIN_PROOF_KEY_SIZE = 32;

// Exact case-sensitive ASCII; each is followed by one 0x00 delimiter on the wire.
export const LABEL_SALT = "OBDuck/pair-root/salt/v1";
export const LABEL_CTL = "OBDuck/pair-root/ctl/v1";
export const LABEL_ESPNOW_LMK = "OBDuck/pair-root/espnow-lmk/v1";
export const LABEL_JOIN_PROOF = "OBDuck/pair-root/join-proof/v1";

export type PairKeyFault =
    | "PAIR_ROOT_SIZE"
    | "PROJECT_ID_SIZE"
    | "DEVICE_ID_SIZE"
    | "EQUAL_DEVICE_IDS"
    | "NOT_A_PEER";

export class PairKeyError extends Error {
    readonly fault: PairKeyFault;

    constructor(fault: PairKeyFault, message: string) {
        super(message);
        this.name = "PairKeyError";
        this.fault = fault;
    }
}

// Every value of one edge, named canonically: low and high are the two device IDs in unsigned
// lexicographic byte order, so both ends compute the same object whichever end they are.
export interface PairKeys {
    readonly low_id: Uint8Array;
    readonly high_id: Uint8Array;
    readonly ctl_low_to_high: Uint8Array;
    readonly ctl_high_to_low: Uint8Array;
    readonly espnow_lmk: Uint8Array;
    readonly join_proof_low_to_high: Uint8Array;
    readonly join_proof_high_to_low: Uint8Array;
}

// The same keys from one end's point of view.
export interface LocalPairKeys {
    readonly ctl_send: Uint8Array;
    readonly ctl_receive: Uint8Array;
    readonly espnow_lmk: Uint8Array;
    readonly join_proof_prove: Uint8Array;
    readonly join_proof_verify: Uint8Array;
}

const require_size = (value: Uint8Array, size: number, fault: PairKeyFault, name: string): void => {
    if (value.length !== size) {
        throw new PairKeyError(fault, `${name} must be ${size} bytes, got ${value.length}`);
    }
};

const require_device_id = (value: Uint8Array, name: string): void => {
    require_size(value, DEVICE_ID_SIZE, "DEVICE_ID_SIZE", name);
};

// Unsigned lexicographic byte order. Inputs are equal-length here, so no length tie-break.
export const compare_device_ids = (a: Uint8Array, b: Uint8Array): number => {
    const length = Math.min(a.length, b.length);
    for (let index = 0; index < length; index += 1) {
        const left = a[index] ?? 0;
        const right = b[index] ?? 0;
        if (left !== right) {
            return left - right;
        }
    }
    return a.length - b.length;
};

const equal_bytes = (a: Uint8Array, b: Uint8Array): boolean => compare_device_ids(a, b) === 0;

const label_bytes = (label: string): Buffer => Buffer.concat([Buffer.from(label, "ascii"), Buffer.of(0)]);

// Returns [low, high]; refuses equal IDs (docs/14: "Equal IDs are invalid").
export const canonical_peer_ids = (a: Uint8Array, b: Uint8Array): [Uint8Array, Uint8Array] => {
    require_device_id(a, "first device ID");
    require_device_id(b, "second device ID");
    const order = compare_device_ids(a, b);
    if (order === 0) {
        throw new PairKeyError("EQUAL_DEVICE_IDS", "the two device IDs of an edge must differ");
    }
    return order < 0 ? [a, b] : [b, a];
};

export const pair_salt = (project_id: Uint8Array, low_id: Uint8Array, high_id: Uint8Array): Uint8Array => {
    require_size(project_id, PROJECT_ID_SIZE, "PROJECT_ID_SIZE", "project ID");
    return new Uint8Array(
        createHash("sha256").update(label_bytes(LABEL_SALT)).update(project_id).update(low_id).update(high_id).digest()
    );
};

// HKDF-Extract (RFC 5869 section 2.2): HMAC-SHA256 keyed by the salt over the IKM. Exposed so
// the vector's `prk` is checked; the keys themselves come from Node's HKDF below.
export const pair_prk = (salt: Uint8Array, pair_root: Uint8Array): Uint8Array => {
    require_size(pair_root, PAIR_ROOT_SIZE, "PAIR_ROOT_SIZE", "pair root");
    return new Uint8Array(createHmac("sha256", salt).update(pair_root).digest());
};

const expand = (
    pair_root: Uint8Array,
    salt: Uint8Array,
    label: string,
    first_id: Uint8Array,
    second_id: Uint8Array,
    length: number
): Uint8Array => {
    const info = Buffer.concat([label_bytes(label), first_id, second_id]);
    // hkdfSync is Extract then Expand, so each purpose gets its own labelled Expand of the
    // same PRK; nothing is sliced from a longer output.
    return new Uint8Array(hkdfSync("sha256", pair_root, salt, info, length));
};

export const derive_pair_keys = (
    project_id: Uint8Array,
    device_id_a: Uint8Array,
    device_id_b: Uint8Array,
    pair_root: Uint8Array
): PairKeys => {
    require_size(pair_root, PAIR_ROOT_SIZE, "PAIR_ROOT_SIZE", "pair root");
    require_size(project_id, PROJECT_ID_SIZE, "PROJECT_ID_SIZE", "project ID");
    const [low_id, high_id] = canonical_peer_ids(device_id_a, device_id_b);
    const salt = pair_salt(project_id, low_id, high_id);
    return {
        low_id: Uint8Array.from(low_id),
        high_id: Uint8Array.from(high_id),
        ctl_low_to_high: expand(pair_root, salt, LABEL_CTL, low_id, high_id, CTL_KEY_SIZE),
        ctl_high_to_low: expand(pair_root, salt, LABEL_CTL, high_id, low_id, CTL_KEY_SIZE),
        espnow_lmk: expand(pair_root, salt, LABEL_ESPNOW_LMK, low_id, high_id, ESPNOW_LMK_SIZE),
        join_proof_low_to_high: expand(pair_root, salt, LABEL_JOIN_PROOF, low_id, high_id, JOIN_PROOF_KEY_SIZE),
        join_proof_high_to_low: expand(pair_root, salt, LABEL_JOIN_PROOF, high_id, low_id, JOIN_PROOF_KEY_SIZE)
    };
};

// Picks the send/receive and prove/verify keys for the end whose ID is `local_id`.
export const local_pair_keys = (keys: PairKeys, local_id: Uint8Array): LocalPairKeys => {
    require_device_id(local_id, "local device ID");
    if (equal_bytes(local_id, keys.low_id)) {
        return {
            ctl_send: keys.ctl_low_to_high,
            ctl_receive: keys.ctl_high_to_low,
            espnow_lmk: keys.espnow_lmk,
            join_proof_prove: keys.join_proof_low_to_high,
            join_proof_verify: keys.join_proof_high_to_low
        };
    }
    if (equal_bytes(local_id, keys.high_id)) {
        return {
            ctl_send: keys.ctl_high_to_low,
            ctl_receive: keys.ctl_low_to_high,
            espnow_lmk: keys.espnow_lmk,
            join_proof_prove: keys.join_proof_high_to_low,
            join_proof_verify: keys.join_proof_low_to_high
        };
    }
    throw new PairKeyError("NOT_A_PEER", "the local device ID is neither end of this edge");
};
