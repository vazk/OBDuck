// The AEAD seam against RFC 8439 § 2.8.2. Classes 10 to 12 pin it further through their
// vectors; `verify/host_check.ts` runs the same known answer inside Electron (D-111).

import { describe, expect, it } from "vitest";

import { aead_open, aead_seal, AEAD_TAG_SIZE } from "./aead";
import { aead_known_answer_failures } from "./aead_known_answer";

describe("ChaCha20-Poly1305", () => {
    it("gives RFC 8439's known answer, and refuses a changed tag or associated data", () => {
        expect(aead_known_answer_failures()).toStrictEqual([]);
    });

    it("refuses a key or a nonce of the wrong length, and a sealed text shorter than a tag", () => {
        const key = new Uint8Array(32);
        const nonce = new Uint8Array(12);
        expect(() => aead_seal(new Uint8Array(31), nonce, new Uint8Array(0), new Uint8Array(0))).toThrow(RangeError);
        expect(() => aead_seal(key, new Uint8Array(11), new Uint8Array(0), new Uint8Array(0))).toThrow(RangeError);
        expect(aead_open(key, nonce, new Uint8Array(0), new Uint8Array(AEAD_TAG_SIZE - 1))).toBeNull();
    });

    it("seals an empty plaintext to a tag alone, which opens to nothing", () => {
        const key = new Uint8Array(32).fill(7);
        const nonce = new Uint8Array(12).fill(9);
        const sealed = aead_seal(key, nonce, new Uint8Array(3), new Uint8Array(0));
        expect(sealed.length).toBe(AEAD_TAG_SIZE);
        expect(aead_open(key, nonce, new Uint8Array(3), sealed)).toStrictEqual(new Uint8Array(0));
    });
});
