// The Console's bundle builder against the shared, protoc-authored vector.
//
// The firmware accepts every case in provisioning_bundle_v1.json (its own test says so). If
// this builder reproduces those exact bytes from the same fields, then whatever it builds, the
// device accepts. The refusal tests check the builder stops at the desk anything the device
// would stop at commit.

import { describe, expect, it } from "vitest";

import {
    as_array,
    bytes_from_hex,
    field_of,
    hex_from_bytes,
    load_vector,
    number_field,
    string_field
} from "../protocol/vector_corpus";
import type { JsonValue } from "../protocol/vector_corpus";
import { build_bridge_bundle, build_gauge_bundle, build_hub_bundle } from "./bundle_builder";
import type { BridgeRecord, GaugeRecord, ProjectMaterial } from "./bundle_builder";

const vector = load_vector("provisioning_bundle_v1.json");
const accepted = as_array(field_of(vector, "cases"));
const rejected = as_array(field_of(vector, "rejected"));

const hex = (value: JsonValue, key: string): Uint8Array => bytes_from_hex(string_field(value, key));

const project_from = (fields: JsonValue, hub_device_id: Uint8Array): ProjectMaterial => ({
    project_id: hex(fields, "project_id_hex"),
    project_revision: number_field(fields, "project_revision"),
    espnow_channel: number_field(fields, "espnow_channel"),
    broadcast_key: hex(fields, "broadcast_key_hex"),
    signal_dictionary: hex(fields, "signal_dictionary_hex"),
    hub_device_id
});

const case_named = (name: string): JsonValue => {
    const found = accepted.find((entry) => string_field(entry, "name") === name);
    if (found === undefined) {
        throw new Error(`the vector has no case ${name}`);
    }
    return found;
};

const gauge_inputs = (): { project: ProjectMaterial; gauge: GaugeRecord; hardware: string } => {
    const fields = field_of(case_named("gauge_bundle"), "fields");
    return {
        project: project_from(fields, hex(fields, "hub_device_id_hex")),
        gauge: {
            device_id: hex(fields, "device_id_hex"),
            // Not written into a Gauge's own bundle, but the record must still be valid.
            factory_mac: bytes_from_hex("023031323334"),
            pair_root: hex(fields, "hub_pair_root_hex"),
            logical_address: number_field(fields, "logical_address")
        },
        hardware: string_field(fields, "hardware")
    };
};

const hub_inputs = (): { project: ProjectMaterial; roster: GaugeRecord[]; hardware: string } => {
    const fields = field_of(case_named("hub_bundle_with_two_gauges"), "fields");
    return {
        project: project_from(fields, hex(fields, "device_id_hex")),
        roster: as_array(field_of(fields, "roster")).map((entry) => ({
            device_id: hex(entry, "device_id_hex"),
            factory_mac: hex(entry, "factory_mac_hex"),
            pair_root: hex(entry, "pair_root_hex"),
            logical_address: number_field(entry, "logical_address")
        })),
        hardware: string_field(fields, "hardware")
    };
};

// A Bridge's bundle carries no Hub ID (D-069), so the vector's fields name none. The project
// still has one, reserved at creation; any non-zero ID other than the Bridge's own stands in.
const PROJECT_HUB_ID = bytes_from_hex("404142434445464748494a4b4c4d4e4f");

const bridge_inputs = (): { project: ProjectMaterial; bridge: BridgeRecord; hardware: string } => {
    const fields = field_of(case_named("bridge_bundle"), "fields");
    return {
        project: project_from(fields, PROJECT_HUB_ID),
        bridge: { device_id: hex(fields, "device_id_hex") },
        hardware: string_field(fields, "hardware")
    };
};

describe("the builder reproduces the protoc bytes the firmware accepts", () => {
    it("builds a Gauge's bundle byte for byte", () => {
        const { project, gauge, hardware } = gauge_inputs();
        expect(hex_from_bytes(build_gauge_bundle(project, gauge, hardware))).toBe(
            string_field(case_named("gauge_bundle"), "encoded_hex")
        );
    });

    it("builds a Hub's bundle byte for byte, roster in the order given", () => {
        const { project, roster, hardware } = hub_inputs();
        expect(hex_from_bytes(build_hub_bundle(project, roster, hardware))).toBe(
            string_field(case_named("hub_bundle_with_two_gauges"), "encoded_hex")
        );
    });

    it("builds a receive-only Bridge's bundle byte for byte, with no pairwise material", () => {
        const { project, bridge, hardware } = bridge_inputs();
        expect(hex_from_bytes(build_bridge_bundle(project, bridge, hardware))).toBe(
            string_field(case_named("bridge_bundle"), "encoded_hex")
        );
    });

    it("covers every accepted case in the vector", () => {
        // A case added to the file without a builder test here would prove nothing.
        expect(accepted.map((entry) => string_field(entry, "name")).sort()).toEqual(
            ["bridge_bundle", "gauge_bundle", "hub_bundle_with_two_gauges"]
        );
    });
});

describe("the builder refuses at the desk what the device would refuse at commit", () => {
    it("refuses an all-zero or short key", () => {
        const { project, gauge, hardware } = gauge_inputs();
        expect(() =>
            build_gauge_bundle({ ...project, broadcast_key: new Uint8Array(32) }, gauge, hardware)
        ).toThrow(RangeError);
        expect(() =>
            build_gauge_bundle(project, { ...gauge, pair_root: gauge.pair_root.slice(0, 31) }, hardware)
        ).toThrow(RangeError);
    });

    it("refuses a channel outside 1 to 11", () => {
        const { project, gauge, hardware } = gauge_inputs();
        for (const channel of [0, 12, 14, 6.5]) {
            expect(() => build_gauge_bundle({ ...project, espnow_channel: channel }, gauge, hardware)).toThrow(
                RangeError
            );
        }
        expect(() => build_gauge_bundle({ ...project, espnow_channel: 11 }, gauge, hardware)).not.toThrow();
    });

    it("refuses a Gauge that names itself as its Hub", () => {
        const { project, gauge, hardware } = gauge_inputs();
        expect(() =>
            build_gauge_bundle({ ...project, hub_device_id: gauge.device_id }, gauge, hardware)
        ).toThrow(/own Hub/u);
    });

    it("refuses a roster that is empty, too long, repeats a Gauge, or names the Hub", () => {
        const { project, roster, hardware } = hub_inputs();
        const first = roster[0] as GaugeRecord;
        expect(() => build_hub_bundle(project, [], hardware)).toThrow(RangeError);
        expect(() => build_hub_bundle(project, new Array<GaugeRecord>(9).fill(first), hardware)).toThrow(
            RangeError
        );
        expect(() => build_hub_bundle(project, [first, { ...first }], hardware)).toThrow(/repeats/u);
        expect(() =>
            build_hub_bundle(project, [{ ...first, device_id: project.hub_device_id }], hardware)
        ).toThrow(/names the Hub/u);
    });

    it("refuses two roster entries with one factory MAC, at the second (D-086)", () => {
        // The Hub's peer table is keyed by MAC: a second entry would replace the first Gauge's LMK.
        const { project, roster, hardware } = hub_inputs();
        const [first, second] = roster as [GaugeRecord, GaugeRecord];
        expect(() => build_hub_bundle(project, [first, { ...second, factory_mac: Uint8Array.from(first.factory_mac) }], hardware))
            .toThrow(/roster\[1\] repeats roster\[0\]'s factory MAC: MAC_CONFLICT/u);
    });

    it("refuses a group MAC in the roster", () => {
        const { project, roster, hardware } = hub_inputs();
        const first = roster[0] as GaugeRecord;
        const group_mac = Uint8Array.from([0x03, ...first.factory_mac.slice(1)]);
        expect(() => build_hub_bundle(project, [{ ...first, factory_mac: group_mac }], hardware)).toThrow(
            /unicast/u
        );
    });

    it("refuses a Bridge with the Hub's ID, a bad ID, or a bad project", () => {
        const { project, bridge, hardware } = bridge_inputs();
        expect(() => build_bridge_bundle(project, { device_id: project.hub_device_id }, hardware)).toThrow(
            /Hub's ID/u
        );
        expect(() => build_bridge_bundle(project, { device_id: new Uint8Array(16) }, hardware)).toThrow(
            RangeError
        );
        expect(() => build_bridge_bundle({ ...project, espnow_channel: 12 }, bridge, hardware)).toThrow(
            RangeError
        );
        expect(() =>
            build_bridge_bundle({ ...project, broadcast_key: new Uint8Array(32) }, bridge, hardware)
        ).toThrow(RangeError);
    });

    it("refuses a hardware string the firmware's field cannot hold", () => {
        const { project, gauge } = gauge_inputs();
        expect(() => build_gauge_bundle(project, gauge, "x".repeat(33))).toThrow(RangeError);
        expect(() => build_gauge_bundle(project, gauge, "")).toThrow(RangeError);
        expect(() => build_gauge_bundle(project, gauge, "x".repeat(32))).not.toThrow();
    });
});

describe("the builder refuses D-084's address faults at the desk", () => {
    it("carries the vector's addresses: a Gauge its own, the Hub 0 and one per roster entry", () => {
        expect(number_field(field_of(case_named("gauge_bundle"), "fields"), "logical_address")).toBe(0x20);
        expect(hub_inputs().roster.map((gauge) => gauge.logical_address)).toEqual([0x20, 0x21]);
        expect(number_field(field_of(case_named("hub_bundle_with_two_gauges"), "fields"), "logical_address")).toBe(0);
    });

    // Each address refusal case in the vector, and what the builder is asked that would make it.
    // A Hub carrying its own address cannot be asked for: build_hub_bundle takes no own address
    // and always writes 0, which the byte-for-byte Hub case above pins.
    const desk_refusals: Record<string, () => unknown> = {
        gauge_without_a_logical_address: () => {
            const { project, gauge, hardware } = gauge_inputs();
            return build_gauge_bundle(project, { ...gauge, logical_address: 0 }, hardware);
        },
        gauge_address_0x40: () => {
            const { project, gauge, hardware } = gauge_inputs();
            return build_gauge_bundle(project, { ...gauge, logical_address: 0x40 }, hardware);
        },
        roster_naming_one_address_twice: () => {
            const { project, roster, hardware } = hub_inputs();
            const [first, second] = roster as [GaugeRecord, GaugeRecord];
            return build_hub_bundle(project, [first, { ...second, logical_address: first.logical_address }], hardware);
        },
        roster_entry_without_a_logical_address: () => {
            const { project, roster, hardware } = hub_inputs();
            const [first, second] = roster as [GaugeRecord, GaugeRecord];
            return build_hub_bundle(project, [first, { ...second, logical_address: 0 }], hardware);
        }
    };

    it("refuses every address case the firmware refuses, with the vector's error named", () => {
        const address_cases = rejected.filter((entry) => /ADDRESS_/u.test(string_field(entry, "error")));
        const names = address_cases.map((entry) => string_field(entry, "name")).sort();
        expect(names).toEqual([...Object.keys(desk_refusals), "hub_carrying_its_own_logical_address"].sort());
        for (const entry of address_cases) {
            const name = string_field(entry, "name");
            const attempt = desk_refusals[name];
            if (attempt === undefined) {
                continue;
            }
            expect(attempt, name).toThrow(new RegExp(string_field(entry, "error"), "u"));
        }
    });

    it("refuses a non-integer or 0x1F Gauge address, and accepts both ends of the range", () => {
        const { project, gauge, hardware } = gauge_inputs();
        for (const address of [0x1f, 32.5, -1]) {
            expect(() => build_gauge_bundle(project, { ...gauge, logical_address: address }, hardware)).toThrow(
                RangeError
            );
        }
        for (const address of [0x20, 0x3f]) {
            expect(() => build_gauge_bundle(project, { ...gauge, logical_address: address }, hardware)).not.toThrow();
        }
    });
});
