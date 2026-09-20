// The corpus is present, parses, and is big enough to be worth running.
//
// A corpus that silently shrank to nothing would let every conformance test in this directory
// pass by iterating an empty array.

import { describe, expect, it } from "vitest";

import {
    as_array,
    bytes_from_hex,
    field_of,
    hex_from_bytes,
    load_vector
} from "./vector_corpus";

describe("the committed USB vector corpus", () => {
    it("is present and every file parses", () => {
        const files = [
            "usb_framing_v1.json",
            "usb_framing_cases_v1.json",
            "usb_framing_failures_v1.json",
            "usb_messages_v1.json",
            "usb_authority_v1.json"
        ];
        for (const file of files) {
            expect(() => load_vector(file), file).not.toThrow();
        }
    });

    it("carries enough cases to be worth running", () => {
        // A corpus that silently shrank to nothing would let every conformance test below
        // pass by iterating an empty array.
        expect(as_array(field_of(load_vector("usb_framing_cases_v1.json"), "cases")).length)
            .toBeGreaterThanOrEqual(7);
        expect(as_array(field_of(load_vector("usb_framing_failures_v1.json"), "cases")).length)
            .toBeGreaterThanOrEqual(15);
        expect(as_array(field_of(load_vector("usb_messages_v1.json"), "cases")).length)
            .toBeGreaterThanOrEqual(20);
        expect(as_array(field_of(load_vector("usb_authority_v1.json"), "checks")).length)
            .toBeGreaterThanOrEqual(10);
    });

    it("round trips hex in both directions", () => {
        expect(hex_from_bytes(bytes_from_hex("004f7e01ff"))).toBe("004f7e01ff");
        expect(() => bytes_from_hex("abc")).toThrow();
        expect(() => bytes_from_hex("zz")).toThrow();
    });
});
