// The Console's half of the authority boundary, driven from the same vector file the
// firmware dispatcher is driven from.
//
// The firmware runs `checks` against its real dispatcher; the Console runs them against the
// client guard that refuses to emit a local-USB-only type on a transport that is not local,
// and against the shared table that says where the boundary is. A shared vector only one side
// executes does not close a gate.

import { describe, expect, it } from "vitest";

import {
    as_array,
    boolean_field,
    field_of,
    load_vector,
    number_field,
    string_field
} from "./vector_corpus";
import {
    expected_dispatch_refusal,
    guard_outbound_request,
    is_hub_only,
    is_implemented_in_g2,
    is_implemented_in_this_build,
    is_local_usb_only,
    is_registered_type,
    mutates_hub_state,
    PEER_ROLE,
    TRANSPORT_ORIGIN
} from "./authority";
import type { PeerRoleValue, TransportOriginValue } from "./authority";
import { DETAIL_CODE, MESSAGE_TYPE, STATUS_CODE } from "./usb_constants";

const file = load_vector("usb_authority_v1.json");
const types = as_array(field_of(file, "types"));
const checks = as_array(field_of(file, "checks"));

const origin_from_name = (name: string): TransportOriginValue =>
    name === "radio" ? TRANSPORT_ORIGIN.RADIO : TRANSPORT_ORIGIN.LOCAL_USB;

const role_from_name = (name: string): PeerRoleValue => {
    if (name === "gauge") {
        return PEER_ROLE.GAUGE;
    }
    if (name === "bridge") {
        return PEER_ROLE.BRIDGE;
    }
    if (name === "console") {
        return PEER_ROLE.CONSOLE;
    }
    return PEER_ROLE.UNKNOWN;
};

describe("the frozen registry", () => {
    it.each(types.map((entry) => [string_field(entry, "name"), entry] as const))(
        "%s has the properties the shared vector file gives it",
        (_name, entry) => {
            const message_type = number_field(entry, "message_type");
            expect(is_registered_type(message_type)).toBe(true);
            expect(is_local_usb_only(message_type)).toBe(
                boolean_field(entry, "local_usb_only")
            );
            expect(mutates_hub_state(message_type)).toBe(
                boolean_field(entry, "mutates_hub_state")
            );
            expect(is_hub_only(message_type)).toBe(boolean_field(entry, "hub_only"));
            expect(is_implemented_in_g2(message_type)).toBe(
                boolean_field(entry, "implemented_in_g2")
            );
        }
    );

    it("implements in this build the G2 families, ExecuteCommand and the object family, and nothing else", () => {
        // The shared file says implemented_in_g2, which stays false for ExecuteCommand and for
        // the object family: steps 7 and 7b added them after the gate. This build's notion
        // mirrors the firmware dispatcher's `!is_implemented_in_g2(type) && !(execute_command &&
        // commands_available())` and its object rule for a Gauge with an object service.
        const object_family = new Set<number>([
            MESSAGE_TYPE.IDENTIFY_GAUGE,
            MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER,
            MESSAGE_TYPE.WRITE_OBJECT_CHUNK,
            MESSAGE_TYPE.GET_OBJECT_TRANSFER_STATUS,
            MESSAGE_TYPE.COMMIT_OBJECT_TRANSFER,
            MESSAGE_TYPE.ABORT_OBJECT_TRANSFER,
            MESSAGE_TYPE.GET_OBJECT_STATUS
        ]);
        for (const entry of types) {
            const message_type = number_field(entry, "message_type");
            const expected = boolean_field(entry, "implemented_in_g2") ||
                message_type === MESSAGE_TYPE.EXECUTE_COMMAND || object_family.has(message_type);
            expect(is_implemented_in_this_build(message_type), string_field(entry, "name")).toBe(expected);
        }
    });

    it("lets the Console send the object family on a directly attached interface, and a Hub refuse it", () => {
        for (const message_type of [MESSAGE_TYPE.IDENTIFY_GAUGE, MESSAGE_TYPE.BEGIN_OBJECT_TRANSFER, MESSAGE_TYPE.GET_OBJECT_STATUS]) {
            expect(guard_outbound_request(message_type, TRANSPORT_ORIGIN.LOCAL_USB).allowed).toBe(true);
            const hub = expected_dispatch_refusal(message_type, TRANSPORT_ORIGIN.LOCAL_USB, PEER_ROLE.CONSOLE);
            expect(hub.detail_code).toBe(DETAIL_CODE.NOT_IMPLEMENTED_IN_THIS_BUILD);
        }
    });

    it("lists exactly the types the Console knows about", () => {
        const from_file = new Set(types.map((entry) => number_field(entry, "message_type")));
        const from_code = new Set<number>(Object.values(MESSAGE_TYPE));
        expect([...from_code].filter((value) => !from_file.has(value))).toStrictEqual([]);
        expect([...from_file].filter((value) => !from_code.has(value))).toStrictEqual([]);
    });

    it("agrees with the file about every status and detail code", () => {
        const status_codes = field_of(file, "status_codes");
        for (const [name, value] of Object.entries(STATUS_CODE)) {
            expect(number_field(status_codes, name), name).toBe(value);
        }
        const detail_codes = field_of(file, "detail_codes");
        for (const [name, value] of Object.entries(DETAIL_CODE)) {
            expect(number_field(detail_codes, name), name).toBe(value);
        }
    });
});

describe("the shared authority checks", () => {
    it.each(checks.map((entry) => [string_field(entry, "name"), entry] as const))(
        "%s is answered as specified",
        (_name, entry) => {
            const expectation = field_of(entry, "expect");
            const result = expected_dispatch_refusal(
                number_field(entry, "message_type"),
                origin_from_name(string_field(entry, "origin")),
                role_from_name(string_field(entry, "peer_role"))
            );
            const message_type = number_field(entry, "message_type");
            expect(result.status).toBe(number_field(expectation, "status"));
            expect(result.detail_code).toBe(number_field(expectation, "detail_code"));
            // `allowed` is what a caller branches on, so it must say what the status says.
            expect(result.allowed).toBe(result.status === STATUS_CODE.OK);
            // The Console cannot watch the Hub's state, but its answer says whether the request
            // could change it: only an allowed request of a mutating type can.
            expect(result.allowed && mutates_hub_state(message_type)).toBe(
                boolean_field(expectation, "state_changed")
            );
        }
    );

    it("does not let transport authentication buy a Gauge a mutation", () => {
        // D-048 in one assertion: the function does not take an "authenticated" argument at
        // all, so a valid pairwise key cannot be an input to the decision.
        for (const entry of types) {
            if (!boolean_field(entry, "mutates_hub_state")) {
                continue;
            }
            const message_type = number_field(entry, "message_type");
            for (const origin of [TRANSPORT_ORIGIN.LOCAL_USB, TRANSPORT_ORIGIN.RADIO]) {
                const result = expected_dispatch_refusal(message_type, origin, PEER_ROLE.GAUGE);
                expect(result.allowed, string_field(entry, "name")).toBe(false);
                expect(result.status).toBe(STATUS_CODE.PERMISSION_DENIED);
            }
        }
    });
});

describe("the outbound guard", () => {
    it("refuses to emit a local-USB-only type on a radio transport", () => {
        for (const entry of types) {
            if (!boolean_field(entry, "local_usb_only")) {
                continue;
            }
            const message_type = number_field(entry, "message_type");
            const refused = guard_outbound_request(message_type, TRANSPORT_ORIGIN.RADIO);
            expect(refused.allowed, string_field(entry, "name")).toBe(false);
            expect(refused.detail_code).toBe(DETAIL_CODE.LOCAL_USB_ONLY);
            expect(refused.reason.length).toBeGreaterThan(0);
        }
    });

    it("allows the G2 families on a directly attached interface", () => {
        for (const entry of types) {
            if (!boolean_field(entry, "implemented_in_g2")) {
                continue;
            }
            const message_type = number_field(entry, "message_type");
            expect(
                guard_outbound_request(message_type, TRANSPORT_ORIGIN.LOCAL_USB).allowed,
                string_field(entry, "name")
            ).toBe(true);
        }
    });

    it("allows ExecuteCommand on a directly attached interface and nowhere else", () => {
        expect(guard_outbound_request(MESSAGE_TYPE.EXECUTE_COMMAND, TRANSPORT_ORIGIN.LOCAL_USB).allowed)
            .toBe(true);
        const radio = guard_outbound_request(MESSAGE_TYPE.EXECUTE_COMMAND, TRANSPORT_ORIGIN.RADIO);
        expect(radio.allowed).toBe(false);
        expect(radio.detail_code).toBe(DETAIL_CODE.LOCAL_USB_ONLY);
    });

    it("lets the Hub's dispatcher take ExecuteCommand from a local Console, never from a Gauge", () => {
        expect(expected_dispatch_refusal(
            MESSAGE_TYPE.EXECUTE_COMMAND, TRANSPORT_ORIGIN.LOCAL_USB, PEER_ROLE.CONSOLE).allowed).toBe(true);
        const gauge = expected_dispatch_refusal(
            MESSAGE_TYPE.EXECUTE_COMMAND, TRANSPORT_ORIGIN.LOCAL_USB, PEER_ROLE.GAUGE);
        expect(gauge.allowed).toBe(false);
        expect(gauge.detail_code).toBe(DETAIL_CODE.GAUGE_MAY_NOT_MUTATE);
    });

    it("refuses a registered type this build does not implement", () => {
        const refused = guard_outbound_request(MESSAGE_TYPE.LIST_LOGS, TRANSPORT_ORIGIN.LOCAL_USB);
        expect(refused.allowed).toBe(false);
        expect(refused.status).toBe(STATUS_CODE.UNSUPPORTED);
        expect(refused.detail_code).toBe(DETAIL_CODE.NOT_IMPLEMENTED_IN_THIS_BUILD);
    });

    it("refuses a type that is not in the registry at all", () => {
        const refused = guard_outbound_request(0x0999, TRANSPORT_ORIGIN.LOCAL_USB);
        expect(refused.allowed).toBe(false);
        expect(refused.detail_code).toBe(DETAIL_CODE.UNKNOWN_MESSAGE_TYPE);
    });
});
