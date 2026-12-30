// RFC 8439 § 2.8.2's AEAD known answer, run through `aead.ts`.
//
// Shared by `aead.test.ts`, under Node, and `verify/host_check.ts`, under Electron. The second
// is the one that matters: Electron's BoringSSL has no ChaCha20-Poly1305 (D-111), so only a
// check run inside Electron shows the implementation the app ships is one it can run.

import { aead_open, aead_seal } from "./aead";

const from_hex = (hex: string): Uint8Array => Uint8Array.from(Buffer.from(hex, "hex"));
const to_hex = (bytes: Uint8Array): string => Buffer.from(bytes).toString("hex");

const KEY = Uint8Array.from({ length: 32 }, (_, index) => 0x80 + index);
const NONCE = from_hex("070000004041424344454647");
const AAD = from_hex("50515253c0c1c2c3c4c5c6c7");
const PLAINTEXT = new TextEncoder().encode(
    "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it."
);
const SEALED_HEX =
    "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6" +
    "3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36" +
    "92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc" +
    "3ff4def08e4b7a9de576d26586cec64b6116" +
    "1ae10b594f09e26a7e902ecbd0600691";

/** Every way the known answer failed, or an empty list. */
export const aead_known_answer_failures = (): string[] => {
    const failures: string[] = [];
    const sealed = aead_seal(KEY, NONCE, AAD, PLAINTEXT);
    if (to_hex(sealed) !== SEALED_HEX) {
        failures.push("seal does not give RFC 8439's ciphertext and tag");
    }
    const opened = aead_open(KEY, NONCE, AAD, from_hex(SEALED_HEX));
    if (opened === null || to_hex(opened) !== to_hex(PLAINTEXT)) {
        failures.push("open does not recover RFC 8439's plaintext");
    }
    const tampered = from_hex(SEALED_HEX);
    const last = tampered.length - 1;
    tampered[last] = (tampered[last] ?? 0) ^ 0x01;
    if (aead_open(KEY, NONCE, AAD, tampered) !== null) {
        failures.push("open accepts a tag with one bit changed");
    }
    const other_aad = Uint8Array.from(AAD);
    other_aad[0] = (other_aad[0] ?? 0) ^ 0x01;
    if (aead_open(KEY, NONCE, other_aad, from_hex(SEALED_HEX)) !== null) {
        failures.push("open accepts other associated data");
    }
    return failures;
};
