import { describe, expect, it } from "vitest";

import {
    classify_slcan_reply,
    hello_probe_allowed,
    SLCAN_BELL,
    SLCAN_VERSION_QUERY
} from "./slcan_identification";

const bytes = (text: string): Uint8Array => Uint8Array.from(Buffer.from(text, "latin1"));

describe("SLCAN identification", () => {
    it("asks with the read-only version query", () => {
        expect(Array.from(SLCAN_VERSION_QUERY)).toStrictEqual([0x56, 0x0d]);
    });

    it("recognises a LAWICEL version reply", () => {
        expect(classify_slcan_reply(bytes("V1013\r"))).toBe("slcan");
        expect(classify_slcan_reply(bytes("v0100\r"))).toBe("slcan");
    });

    it("recognises a bare BELL as an SLCAN parser rejecting the command", () => {
        expect(classify_slcan_reply(Uint8Array.from([SLCAN_BELL]))).toBe("slcan");
    });

    it("classifies the start of a product record as not SLCAN", () => {
        // A COBS record from a product interface: code byte, then the magic O D.
        expect(classify_slcan_reply(Uint8Array.from([0x04, 0x4f, 0x44, 0x01]))).toBe("not_slcan");
    });

    it("stays undecided on silence or an unterminated version reply", () => {
        expect(classify_slcan_reply(new Uint8Array(0))).toBe("undecided");
        expect(classify_slcan_reply(bytes("V10"))).toBe("undecided");
    });

    it("never allows Hello on anything but a positive not-SLCAN classification", () => {
        expect(hello_probe_allowed("not_slcan")).toBe(true);
        expect(hello_probe_allowed("slcan")).toBe(false);
        expect(hello_probe_allowed("undecided")).toBe(false);
    });
});
