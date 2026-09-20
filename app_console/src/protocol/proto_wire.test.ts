// The hand-rolled protobuf writer's domain checks.
//
// A field typed uint32 in schema/usb.proto must not accept a negative, fractional or
// over-wide JavaScript number. Left unchecked, -1 became a malformed varint that desynced
// every field after it, and 2^40 became a 41-bit varint on a 32-bit field; both surfaced at
// the device as MALFORMED_PAYLOAD instead of at the Console as an immediate error.

import { describe, expect, it } from "vitest";

import { ProtoWriter } from "./proto_wire";

describe("ProtoWriter integer domains", () => {
    it("refuses a negative uint32", () => {
        expect(() => new ProtoWriter().uint32_field(1, -1)).toThrow(RangeError);
    });

    it("refuses a uint32 above 2^32 - 1", () => {
        expect(() => new ProtoWriter().uint32_field(1, 2 ** 32)).toThrow(RangeError);
    });

    it("refuses a fractional integer field", () => {
        expect(() => new ProtoWriter().uint32_field(1, 1.5)).toThrow(RangeError);
    });

    it("refuses a uint64 beyond the safe integer range", () => {
        expect(() => new ProtoWriter().uint64_field(1, 2 ** 53)).toThrow(RangeError);
    });

    it("refuses a negative enum", () => {
        expect(() => new ProtoWriter().enum_field(1, -1)).toThrow(RangeError);
    });

    it("accepts the largest uint32 and encodes it in five bytes", () => {
        const writer = new ProtoWriter();
        writer.uint32_field(1, 0xffffffff);
        expect(Array.from(writer.finish())).toStrictEqual([0x08, 0xff, 0xff, 0xff, 0xff, 0x0f]);
    });
});
