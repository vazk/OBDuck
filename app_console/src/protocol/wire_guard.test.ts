// The guard against everything the generated decoder would let through.
//
// These are not round-trip tests: the vectors in `messages.test.ts` cover the bytes. What
// is checked here is the *refusals*, because a guard that accepts everything passes every
// round-trip test ever written. Each case is built byte by byte so the thing under test is
// visible in the test, rather than produced by the encoder it is meant to police.

import { describe, expect, it } from "vitest";

import { MESSAGES } from "./generated/descriptors";
import { accepts, inspect } from "./wire_guard";

/** A field key: the number and its wire type, as protobuf packs them into one varint. */
const key = (field_number: number, wire_type: number): number[] => {
    return varint(field_number * 8 + wire_type);
};

const varint = (value: number): number[] => {
    const out: number[] = [];
    let remaining = value;
    do {
        const low = remaining % 128;
        remaining = Math.floor(remaining / 128);
        out.push(remaining > 0 ? low + 128 : low);
    } while (remaining > 0);
    return out;
};

const length_delimited = (field_number: number, payload: number[]): number[] => {
    return [...key(field_number, 2), ...varint(payload.length), ...payload];
};

const ascii = (text: string): number[] => [...text].map((character) => character.charCodeAt(0));

const bytes = (...parts: number[][]): Uint8Array => new Uint8Array(parts.flat());

describe("a well-formed message", () => {
    it("is accepted", () => {
        // HelloRequest: major 1, minor 0, version "1.0.0".
        const payload = bytes(
            [...key(1, 0), ...varint(1)],
            length_delimited(3, ascii("1.0.0"))
        );
        expect(accepts(payload, "obduck.usb.HelloRequest")).toBe(true);
    });

    it("is accepted when it is empty, because every field is optional in proto3", () => {
        expect(accepts(new Uint8Array(0), "obduck.usb.HelloRequest")).toBe(true);
    });
});

describe("wire types", () => {
    it("refuses a known field that arrives with the wrong one", () => {
        // console_protocol_major is a varint field, sent here as length-delimited.
        const payload = bytes(length_delimited(1, [1, 2, 3]));
        const refusal = inspect(payload, "obduck.usb.HelloRequest");

        expect(refusal).not.toBeNull();
        expect(refusal?.field).toBe("obduck.usb.HelloRequest.console_protocol_major");
        expect(refusal?.reason).toContain("wire type 2");
    });

    it("skips an unknown field whatever wire type it carries", () => {
        // A field a newer minor added, as a varint and again as a length-delimited run.
        const payload = bytes(
            [...key(1, 0), ...varint(1)],
            [...key(900, 0), ...varint(7)],
            length_delimited(901, ascii("added later"))
        );
        expect(accepts(payload, "obduck.usb.HelloRequest")).toBe(true);
    });

    it("refuses a deprecated group, which cannot be skipped safely", () => {
        const payload = bytes([...key(900, 3)]);
        const refusal = inspect(payload, "obduck.usb.HelloRequest");

        expect(refusal).not.toBeNull();
        expect(refusal?.reason).toContain("wire type 3");
    });

    it("refuses field number zero, which does not exist", () => {
        const payload = bytes([...key(0, 0), ...varint(1)]);
        const refusal = inspect(payload, "obduck.usb.HelloRequest");

        expect(refusal).not.toBeNull();
        expect(refusal?.reason).toContain("field number 0");
    });
});

describe("varints", () => {
    it("refuses one whose continuation bit runs off the end", () => {
        const payload = bytes([...key(1, 0)], [0x80, 0x80]);
        expect(accepts(payload, "obduck.usb.HelloRequest")).toBe(false);
    });

    it("refuses one longer than ten bytes", () => {
        const eleven = [0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01];
        const payload = bytes([...key(2, 0)], eleven);
        expect(accepts(payload, "obduck.usb.TelemetryEvent")).toBe(false);
    });

    it("refuses a tenth byte carrying bits above the sixty-fourth", () => {
        const ten = [0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x7f];
        const payload = bytes([...key(2, 0)], ten);
        expect(accepts(payload, "obduck.usb.TelemetryEvent")).toBe(false);
    });
});

describe("integer domains", () => {
    it("refuses 2^32 on a uint32 field", () => {
        const payload = bytes([...key(1, 0)], varint(2 ** 32));
        const refusal = inspect(payload, "obduck.usb.HelloRequest");

        expect(refusal).not.toBeNull();
        expect(refusal?.field).toBe("obduck.usb.HelloRequest.console_protocol_major");
        expect(refusal?.reason).toContain("outside the field's domain");
    });

    it("accepts the same value on a uint64 field, which is what 64 bits are for", () => {
        // TelemetryEvent.monotonic_us is a microsecond clock; 2^32 microseconds is
        // about 71 minutes of uptime, so refusing it would break a Hub before lunch.
        const payload = bytes([...key(2, 0)], varint(2 ** 32));
        expect(accepts(payload, "obduck.usb.TelemetryEvent")).toBe(true);
    });

    it("accepts the largest legal uint32", () => {
        const payload = bytes([...key(1, 0)], varint(0xffffffff));
        expect(accepts(payload, "obduck.usb.HelloRequest")).toBe(true);
    });
});

describe("the schema's bounds", () => {
    it("accepts a string of exactly its budget", () => {
        const payload = bytes(length_delimited(3, ascii("a".repeat(32))));
        expect(accepts(payload, "obduck.usb.HelloRequest")).toBe(true);
    });

    it("refuses one character more", () => {
        const payload = bytes(length_delimited(3, ascii("a".repeat(33))));
        const refusal = inspect(payload, "obduck.usb.HelloRequest");

        expect(refusal).not.toBeNull();
        expect(refusal?.field).toBe("obduck.usb.HelloRequest.console_version");
        expect(refusal?.reason).toContain("32 characters");
    });

    it("refuses a seventeen-byte device id against a sixteen-byte bound", () => {
        const payload = bytes(length_delimited(8, new Array<number>(17).fill(0xab)));
        const refusal = inspect(payload, "obduck.usb.HelloResponse");

        expect(refusal).not.toBeNull();
        expect(refusal?.field).toBe("obduck.usb.HelloResponse.device_id");
        expect(refusal?.reason).toContain("16 bytes");
    });

    it("refuses a seventeenth repeated signal, counting across separate runs", () => {
        const signal = [...key(1, 0), ...varint(1)];
        const parts: number[][] = [];
        for (let index = 0; index < 17; index += 1) {
            parts.push(length_delimited(3, signal));
        }
        const refusal = inspect(bytes(...parts), "obduck.usb.TelemetryEvent");

        expect(refusal).not.toBeNull();
        expect(refusal?.field).toBe("obduck.usb.TelemetryEvent.signals");
        expect(refusal?.reason).toContain("16 entries");
    });

    it("accepts exactly sixteen, one per slot of a topic (D-081)", () => {
        const signal = [...key(1, 0), ...varint(1)];
        const parts: number[][] = [];
        for (let index = 0; index < 16; index += 1) {
            parts.push(length_delimited(3, signal));
        }
        expect(accepts(bytes(...parts), "obduck.usb.TelemetryEvent")).toBe(true);
    });
});

describe("nested messages", () => {
    it("refuses a bound broken inside a submessage", () => {
        // HelloResponse.status is an obduck.usb.ResponseStatus, whose human_detail is
        // bounded at 96 characters. The outer message is well-formed.
        const status = length_delimited(3, ascii("a".repeat(97)));
        const payload = bytes(length_delimited(1, status));
        const refusal = inspect(payload, "obduck.usb.HelloResponse");

        expect(refusal).not.toBeNull();
        expect(refusal?.field).toBe("obduck.usb.ResponseStatus.human_detail");
    });

    it("refuses a submessage claiming more bytes than the payload holds", () => {
        const payload = bytes([...key(1, 2)], varint(64), [1, 2, 3]);
        const refusal = inspect(payload, "obduck.usb.HelloResponse");

        expect(refusal).not.toBeNull();
        expect(refusal?.reason).toContain("run past the end");
    });
});

describe("the descriptor registry", () => {
    it("throws for a message it does not know, rather than accepting it unchecked", () => {
        expect(() => inspect(new Uint8Array(0), "obduck.usb.NotAMessage")).toThrow();
    });

    it("gives every varint field its width, repeated ones included, so the guard assumes none", () => {
        const varint_fields = Object.entries(MESSAGES).flatMap(([message, spec]) =>
            Object.values(spec)
                .filter((field) => field.message === undefined && field.wire_types.includes(0))
                .map((field) => [`${message}.${field.name}`, field] as const));
        expect(varint_fields.some(([, field]) => field.shape === "repeated")).toBe(true);
        for (const [name, field] of varint_fields) {
            expect([32, 64], name).toContain(field.bits);
        }
        expect(MESSAGES["obduck.usb.GetObjectStatusResponse"]?.[3]?.bits).toBe(32);
    });
});
