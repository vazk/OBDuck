// The pair-root KDF against `pair_root_kdf_v1.json` (D-044). The firmware's
// `lib_firmware/components/pair_keys` runs the same file; where the two disagree, the vector
// file is right.

import { describe, expect, it } from "vitest";

import { field_of, hex_field, hex_from_bytes, load_vector, string_field } from "./vector_corpus";
import {
    canonical_peer_ids,
    derive_pair_keys,
    LABEL_CTL,
    LABEL_ESPNOW_LMK,
    LABEL_JOIN_PROOF,
    LABEL_SALT,
    local_pair_keys,
    pair_prk,
    pair_salt,
    PairKeyError,
    type PairKeyFault
} from "./pair_keys";

const vector = load_vector("pair_root_kdf_v1.json");
const inputs = field_of(vector, "inputs");
const labels = field_of(vector, "labels_ascii");
const expected = field_of(vector, "expected");

const pair_root = hex_field(inputs, "pair_root_hex");
const project_id = hex_field(inputs, "project_id_hex");
const low_id = hex_field(inputs, "low_id_hex");
const high_id = hex_field(inputs, "high_id_hex");

const want = (key: string): string => string_field(expected, key);

const expect_fault = (action: () => unknown, fault: PairKeyFault): void => {
    let caught: unknown = null;
    try {
        action();
    } catch (error) {
        caught = error;
    }
    expect(caught).toBeInstanceOf(PairKeyError);
    expect((caught as PairKeyError).fault).toBe(fault);
};

describe("pair-root KDF vector 1", () => {
    it("states the labels this module uses", () => {
        expect(string_field(labels, "salt")).toBe(LABEL_SALT);
        expect(string_field(labels, "ctl")).toBe(LABEL_CTL);
        expect(string_field(labels, "espnow_lmk")).toBe(LABEL_ESPNOW_LMK);
        expect(string_field(labels, "join_proof")).toBe(LABEL_JOIN_PROOF);
    });

    it("reproduces the salt and the PRK", () => {
        const salt = pair_salt(project_id, low_id, high_id);
        expect(hex_from_bytes(salt)).toBe(want("salt_hex"));
        expect(hex_from_bytes(pair_prk(salt, pair_root))).toBe(want("prk_hex"));
    });

    const orders: [string, Uint8Array, Uint8Array][] = [
        ["low then high", low_id, high_id],
        ["high then low (reversed)", high_id, low_id]
    ];

    for (const [name, first, second] of orders) {
        it(`derives every key exactly with the IDs given ${name}`, () => {
            const keys = derive_pair_keys(project_id, first, second, pair_root);
            expect(hex_from_bytes(keys.low_id)).toBe(hex_from_bytes(low_id));
            expect(hex_from_bytes(keys.high_id)).toBe(hex_from_bytes(high_id));
            expect(hex_from_bytes(keys.ctl_low_to_high)).toBe(want("ctl_low_to_high_hex"));
            expect(hex_from_bytes(keys.ctl_high_to_low)).toBe(want("ctl_high_to_low_hex"));
            expect(hex_from_bytes(keys.espnow_lmk)).toBe(want("espnow_lmk_hex"));
            expect(hex_from_bytes(keys.join_proof_low_to_high)).toBe(want("join_proof_low_to_high_hex"));
            expect(hex_from_bytes(keys.join_proof_high_to_low)).toBe(want("join_proof_high_to_low_hex"));
        });
    }

    it("gives the low end high's receive key as its send key, and the reverse", () => {
        const keys = derive_pair_keys(project_id, high_id, low_id, pair_root);
        const low = local_pair_keys(keys, low_id);
        const high = local_pair_keys(keys, high_id);
        expect(hex_from_bytes(low.ctl_send)).toBe(want("ctl_low_to_high_hex"));
        expect(hex_from_bytes(low.ctl_receive)).toBe(want("ctl_high_to_low_hex"));
        expect(hex_from_bytes(low.join_proof_prove)).toBe(want("join_proof_low_to_high_hex"));
        expect(hex_from_bytes(low.join_proof_verify)).toBe(want("join_proof_high_to_low_hex"));
        expect(hex_from_bytes(high.ctl_send)).toBe(want("ctl_high_to_low_hex"));
        expect(hex_from_bytes(high.ctl_receive)).toBe(want("ctl_low_to_high_hex"));
        expect(hex_from_bytes(high.join_proof_prove)).toBe(want("join_proof_high_to_low_hex"));
        expect(hex_from_bytes(high.join_proof_verify)).toBe(want("join_proof_low_to_high_hex"));
        expect(hex_from_bytes(low.espnow_lmk)).toBe(want("espnow_lmk_hex"));
        expect(hex_from_bytes(high.espnow_lmk)).toBe(want("espnow_lmk_hex"));
    });
});

describe("canonical peer order", () => {
    it("sorts as unsigned bytes, not as signed bytes", () => {
        const small = new Uint8Array(16).fill(0x7f);
        const large = new Uint8Array(16).fill(0x80);
        const [low, high] = canonical_peer_ids(large, small);
        expect(hex_from_bytes(low)).toBe(hex_from_bytes(small));
        expect(hex_from_bytes(high)).toBe(hex_from_bytes(large));
    });

    it("decides on the first differing byte", () => {
        const a = new Uint8Array(16).fill(0xff);
        const b = new Uint8Array(16).fill(0x00);
        a[0] = 0x01;
        b[0] = 0x02;
        const [low] = canonical_peer_ids(b, a);
        expect(hex_from_bytes(low)).toBe(hex_from_bytes(a));
    });
});

describe("refusals", () => {
    const sizes: [string, number][] = [
        ["empty", 0],
        ["one short", -1],
        ["one long", 1]
    ];

    for (const [name, delta] of sizes) {
        it(`refuses a pair root that is ${name}`, () => {
            const bad = new Uint8Array(delta === 0 ? 0 : 32 + delta);
            expect_fault(() => derive_pair_keys(project_id, low_id, high_id, bad), "PAIR_ROOT_SIZE");
        });

        it(`refuses a project ID that is ${name}`, () => {
            const bad = new Uint8Array(delta === 0 ? 0 : 16 + delta);
            expect_fault(() => derive_pair_keys(bad, low_id, high_id, pair_root), "PROJECT_ID_SIZE");
        });

        it(`refuses a device ID that is ${name}, in either position`, () => {
            const bad = new Uint8Array(delta === 0 ? 0 : 16 + delta);
            expect_fault(() => derive_pair_keys(project_id, bad, high_id, pair_root), "DEVICE_ID_SIZE");
            expect_fault(() => derive_pair_keys(project_id, low_id, bad, pair_root), "DEVICE_ID_SIZE");
        });
    }

    it("refuses a textual UUID as the wrong length", () => {
        const text = new TextEncoder().encode("10213243-5465-7687-98a9-babcbddcedfe");
        expect_fault(() => derive_pair_keys(project_id, text, high_id, pair_root), "DEVICE_ID_SIZE");
    });

    it("refuses equal device IDs", () => {
        expect_fault(() => derive_pair_keys(project_id, low_id, Uint8Array.from(low_id), pair_root), "EQUAL_DEVICE_IDS");
    });

    it("refuses a local ID that is neither end of the edge", () => {
        const keys = derive_pair_keys(project_id, low_id, high_id, pair_root);
        expect_fault(() => local_pair_keys(keys, project_id), "NOT_A_PEER");
    });
});
