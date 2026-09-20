import { inspect } from "node:util";
import { describe, expect, it } from "vitest";
import { REDACTED_TEXT, SecretValue } from "./secret_value";

const SAMPLE_BYTES = Uint8Array.from([0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04]);
const SAMPLE_BASE64 = "3q2+7wECAwQ=";

describe("SecretValue redaction", () => {
    it("redacts under console.log, which formats with util.inspect", () => {
        expect(inspect(SecretValue.from_bytes(SAMPLE_BYTES))).toBe(REDACTED_TEXT);
    });

    it("redacts inside a template literal", () => {
        expect(`key=${SecretValue.from_bytes(SAMPLE_BYTES)}`).toBe(`key=${REDACTED_TEXT}`);
    });

    it("redacts when serialized into a project file or a log record", () => {
        const serialized = JSON.stringify({ broadcast_key: SecretValue.from_bytes(SAMPLE_BYTES) });

        expect(serialized).toBe(`{"broadcast_key":"${REDACTED_TEXT}"}`);
        expect(serialized).not.toContain(SAMPLE_BASE64);
    });

    it("redacts when nested inside an inspected object", () => {
        const printed = inspect({ project: { key: SecretValue.from_bytes(SAMPLE_BYTES) } }, { depth: 5 });

        expect(printed).toContain(REDACTED_TEXT);
        expect(printed).not.toContain("deadbeef");
    });
});

describe("SecretValue access", () => {
    it("round trips bytes through base64", () => {
        const secret = SecretValue.from_base64(SAMPLE_BASE64);

        expect(secret.expose()).toStrictEqual(Buffer.from(SAMPLE_BYTES));
        expect(secret.expose_base64()).toBe(SAMPLE_BASE64);
    });

    it("reports its length, which is not secret", () => {
        expect(SecretValue.from_bytes(SAMPLE_BYTES).byte_length).toBe(8);
    });

    it("hands out a copy, so a caller cannot mutate the stored value", () => {
        const secret = SecretValue.from_bytes(SAMPLE_BYTES);
        const exposed = secret.expose();
        exposed.fill(0);

        expect(secret.expose()).toStrictEqual(Buffer.from(SAMPLE_BYTES));
    });

    it("refuses an empty value rather than storing a zero-length key", () => {
        expect(() => SecretValue.from_bytes(new Uint8Array(0))).toThrow(/empty/);
    });
});

describe("SecretValue.equals", () => {
    it("matches identical content", () => {
        expect(SecretValue.from_bytes(SAMPLE_BYTES).equals(SecretValue.from_base64(SAMPLE_BASE64))).toBe(true);
    });

    it("rejects different content of the same length", () => {
        const other = Uint8Array.from([...SAMPLE_BYTES.slice(0, 7), 0x05]);

        expect(SecretValue.from_bytes(SAMPLE_BYTES).equals(SecretValue.from_bytes(other))).toBe(false);
    });

    it("rejects a different length without throwing", () => {
        const shorter = SecretValue.from_bytes(SAMPLE_BYTES.slice(0, 4));

        expect(SecretValue.from_bytes(SAMPLE_BYTES).equals(shorter)).toBe(false);
    });
});
