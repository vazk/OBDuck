// ChaCha20-Poly1305 (RFC 8439), the one AEAD the V1 end-to-end envelopes (classes 10 and 11)
// and the provisioning bootstrap's sealed records (class 12) use.
//
// One seam on purpose. It runs on @noble/ciphers (D-111), pure JavaScript, because Electron's
// main process is built on BoringSSL, whose `createCipheriv` does not offer
// "chacha20-poly1305" (checked with Electron 41: "Unknown cipher"); Node's OpenSSL does, which
// is how the tests passed before. Changing the implementation is a change to this file only,
// and the vectors of all three classes pin it.

import { chacha20poly1305 } from "@noble/ciphers/chacha.js";

export const AEAD_KEY_SIZE = 32;
export const AEAD_NONCE_SIZE = 12;
export const AEAD_TAG_SIZE = 16;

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
    // A fresh instance each call: noble's cipher objects are one-use.
    return chacha20poly1305(key, nonce, aad).encrypt(plaintext);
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
    try {
        // decrypt() compares the tag before it returns any plaintext, and throws when it fails.
        return chacha20poly1305(key, nonce, aad).decrypt(sealed);
    } catch {
        return null;
    }
};
