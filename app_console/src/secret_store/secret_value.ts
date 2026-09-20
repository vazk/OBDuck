// A wrapper that makes accidental disclosure of a project key hard.
//
// Step 6's exit criteria require that project keys "never appear in logs" and that public
// project files contain "only secret references". Neither is achievable by asking people to
// remember it. `SecretValue` keeps the bytes in a private field and redacts itself in the
// three ways secret material normally escapes: `console.log`, string interpolation, and
// `JSON.stringify`. Getting at the bytes requires calling `expose()`, which is one greppable
// token in review.

import { inspect } from "node:util";
import { timingSafeEqual } from "node:crypto";

/** What a `SecretValue` renders as wherever it is printed or serialized. */
export const REDACTED_TEXT = "[redacted secret]";

export class SecretValue {
    readonly #bytes: Buffer;

    private constructor(bytes: Buffer) {
        this.#bytes = bytes;
    }

    static from_bytes(bytes: Uint8Array): SecretValue {
        if (bytes.length === 0) {
            throw new Error("SecretValue: refusing to wrap an empty value");
        }

        return new SecretValue(Buffer.from(bytes));
    }

    static from_base64(encoded: string): SecretValue {
        return SecretValue.from_bytes(Buffer.from(encoded, "base64"));
    }

    /** Length is not secret and is often the only thing worth logging about a key. */
    get byte_length(): number {
        return this.#bytes.length;
    }

    /** The one sanctioned way out of the wrapper. Returns a copy; the original stays owned. */
    expose(): Buffer {
        return Buffer.from(this.#bytes);
    }

    /** Base64 of the raw bytes. An exposure — used by the store to hand bytes to encryption. */
    expose_base64(): string {
        return this.#bytes.toString("base64");
    }

    /** Constant-time comparison, so equality checks do not leak content through timing. */
    equals(other: SecretValue): boolean {
        if (other.byte_length !== this.#bytes.length) {
            return false;
        }

        return timingSafeEqual(this.#bytes, other.expose());
    }

    toString(): string {
        return REDACTED_TEXT;
    }

    toJSON(): string {
        return REDACTED_TEXT;
    }

    [inspect.custom](): string {
        return REDACTED_TEXT;
    }
}
