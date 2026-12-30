// ChaCha20-Poly1305 (RFC 8439), the one AEAD the V1 end-to-end envelopes (classes 10 and 11)
// and the provisioning bootstrap's sealed records (class 12) use.
//
// One seam on purpose. It runs on Node's OpenSSL, which is what the tests run on. Electron's
// main process is built on BoringSSL, whose `createCipheriv` does not offer
// "chacha20-poly1305" (checked with Electron 41: "Unknown cipher"), so nothing in a production
// flow may call this until the implementation behind these two functions is one Electron has.
// No production flow calls it yet (V1-B2 wires the first one). Changing the implementation is
// a change to this file only, and the vectors of all three classes pin it.

import { createCipheriv, createDecipheriv } from "node:crypto";

export const AEAD_KEY_SIZE = 32;
export const AEAD_NONCE_SIZE = 12;
export const AEAD_TAG_SIZE = 16;

const ALGORITHM = "chacha20-poly1305";

const require_sizes = (key: Uint8Array, nonce: Uint8Array): void => {
    if (key.length !== AEAD_KEY_SIZE) {
        throw new RangeError(`an AEAD key is ${AEAD_KEY_SIZE} bytes, got ${key.length}`);
    }
    if (nonce.length !== AEAD_NONCE_SIZE) {
        throw new RangeError(`an AEAD nonce is ${AEAD_NONCE_SIZE} bytes, got ${nonce.length}`);
    }
};

/** Returns `ciphertext ‖ tag`. */
export const aead_seal = (
    key: Uint8Array,
    nonce: Uint8Array,
    aad: Uint8Array,
    plaintext: Uint8Array
): Uint8Array => {
    require_sizes(key, nonce);
    const cipher = createCipheriv(ALGORITHM, key, nonce, { authTagLength: AEAD_TAG_SIZE });
    cipher.setAAD(aad, { plaintextLength: plaintext.length });
    const body = Buffer.concat([cipher.update(plaintext), cipher.final()]);
    return new Uint8Array(Buffer.concat([body, cipher.getAuthTag()]));
};

/** The plaintext, or null when `sealed` is shorter than a tag or the tag does not verify. */
export const aead_open = (
    key: Uint8Array,
    nonce: Uint8Array,
    aad: Uint8Array,
    sealed: Uint8Array
): Uint8Array | null => {
    require_sizes(key, nonce);
    if (sealed.length < AEAD_TAG_SIZE) {
        return null;
    }
    const ciphertext = sealed.subarray(0, sealed.length - AEAD_TAG_SIZE);
    const tag = sealed.subarray(sealed.length - AEAD_TAG_SIZE);
    const decipher = createDecipheriv(ALGORITHM, key, nonce, { authTagLength: AEAD_TAG_SIZE });
    decipher.setAAD(aad, { plaintextLength: ciphertext.length });
    decipher.setAuthTag(tag);
    const body = decipher.update(ciphertext);
    try {
        // final() is where the tag is compared, in constant time by OpenSSL.
        return new Uint8Array(Buffer.concat([body, decipher.final()]));
    } catch {
        return null;
    }
};
