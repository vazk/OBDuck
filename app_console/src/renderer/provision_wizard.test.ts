// The wizard's ordering and matching rules, from project summaries and discoveries built by hand.

import { describe, expect, it } from "vitest";

import type { DeviceSummary, DiscoveredDevice, ProjectSummary } from "../ipc/console_ipc";
import { build_wizard, describe_project_change, hub_blocked_reason, WAITING_FOR_VEHICLE_UNIT } from "./provision_wizard";

const HUB_ID = "aa".repeat(16);
const PROJECT_ID = "bb".repeat(16);

const record = (name: string, role: DeviceSummary["role"], change: Partial<DeviceSummary> = {}): DeviceSummary => ({
    name,
    role,
    device_id_hex: role === "hub" ? HUB_ID : `${name.length.toString(16).padStart(2, "0")}`.repeat(16),
    factory_mac_hex: null,
    hardware: null,
    logical_address: role === "gauge" ? 0x20 : null,
    provisioned_revision: null,
    needs_provisioning: true,
    in_hub_roster: false,
    in_provisioned_hub_roster: false,
    pending_transaction_id_hex: null,
    ...change
});

const provisioned_gauge = (name: string, mac: string, revision = 2): DeviceSummary =>
    record(name, "gauge", { factory_mac_hex: mac, provisioned_revision: revision, needs_provisioning: false, in_hub_roster: true });

const project = (devices: DeviceSummary[], revision = 2): ProjectSummary => ({
    directory: "/projects/sti",
    name: "STI",
    project_id_hex: PROJECT_ID,
    console_id_hex: "cc".repeat(16),
    project_revision: revision,
    hub_device_id_hex: HUB_ID,
    espnow_channel: 6,
    secret_store_kind: "os-protected",
    secret_store_backend: "fake",
    dictionary: { name: "obduck/sigdict-canonical/v1", sha256_hex: "dd".repeat(32) },
    display_brightness_percent: null,
    devices
});

const attached = (
    handle: string,
    role: "hub" | "gauge" | "bridge",
    change: Partial<DiscoveredDevice> = {},
    hello: Partial<NonNullable<DiscoveredDevice["hello"]>> = {}
): DiscoveredDevice => ({
    device_handle: handle,
    usb: { device_key: handle, vendor_id: "303a", product_id: "4001", serial_number: handle, has_stable_key: true, port_path: `/dev/${handle}`, port_paths: [] },
    identification: "product",
    busy: false,
    hello: {
        role,
        device_kind: 1,
        hardware: "rev-a",
        firmware: "0.1.0",
        provisioning_state: "factory",
        factory_mac_hex: `02${handle.padEnd(10, "0").slice(0, 10)}`,
        device_id_hex: "",
        project_id_hex: "",
        project_revision: 0,
        pending_transaction_id_hex: "",
        max_bundle_bytes: 8192,
        ...hello
    },
    compatibility: { compatible: true, console_major: 1, console_minor: 0, device_major: 1, device_minor: 0 },
    relation: "factory",
    record_name: null,
    ...change
});

describe("the provisioning wizard's order", () => {
    it("lists the Gauges, then the Bridges, then the Hub last", () => {
        const wizard = build_wizard(project([record("hub", "hub"), record("bridge-1", "bridge"), record("left", "gauge")]), []);
        expect(wizard.steps.map((step) => step.key)).toEqual(["gauge:left", "bridge:bridge-1", "hub"]);
        expect(wizard.next_step_key).toBe("gauge:left");
    });

    it("refuses the Hub while any Gauge needs provisioning, and before any Gauge is in its roster", () => {
        expect(hub_blocked_reason(project([]))).toContain("at least one Gauge");
        const one_waiting = project([provisioned_gauge("left", "021111111111"), record("right", "gauge")]);
        expect(hub_blocked_reason(one_waiting)).toContain("Gauge right first");
        const wizard = build_wizard(one_waiting, [attached("usb-1", "hub")]);
        const hub = wizard.steps.at(-1);
        expect(hub?.key).toBe("hub");
        expect(hub?.blocked_reason).toContain("Gauges first, Hub last");
        expect(wizard.next_step_key).toBe("gauge:right");

        const ready = project([provisioned_gauge("left", "021111111111"), provisioned_gauge("right", "022222222222")]);
        expect(hub_blocked_reason(ready)).toBeNull();
        expect(build_wizard(ready, []).next_step_key).toBe("hub");
    });

    it("shows a Gauge provisioned before its Hub as waiting for the vehicle unit, until the Hub holds the roster", () => {
        const before_hub = build_wizard(project([provisioned_gauge("left", "021111111111")]), []);
        expect(before_hub.steps[0]).toMatchObject({ status: "waiting_for_vehicle_unit", status_label: WAITING_FOR_VEHICLE_UNIT });
        expect(before_hub.steps.at(-1)?.status).toBe("not_yet_provisioned");
        expect(before_hub.complete).toBe(false);

        const hub_stale = build_wizard(project([provisioned_gauge("left", "021111111111"), record("hub", "hub", { provisioned_revision: 2 })]), []);
        expect(hub_stale.steps[0]?.status).toBe("waiting_for_vehicle_unit");

        const done = build_wizard(project([
            { ...provisioned_gauge("left", "021111111111"), in_provisioned_hub_roster: true },
            record("hub", "hub", { provisioned_revision: 2, needs_provisioning: false })
        ]), []);
        expect(done.steps[0]?.status).toBe("provisioned");
        expect(done.complete).toBe(true);
        expect(done.next_step_key).toBeNull();
    });

    it("does not show a Gauge the Hub already admits as waiting when the Hub needs provisioning for another", () => {
        // The Hub holds left's entry; adding right made the Hub need provisioning, not left wait.
        const wizard = build_wizard(project([
            { ...provisioned_gauge("left", "021111111111"), in_provisioned_hub_roster: true },
            provisioned_gauge("right", "022222222222", 3),
            record("hub", "hub", { provisioned_revision: 2, needs_provisioning: true })
        ], 3), []);
        expect(wizard.steps.map((step) => [step.key, step.status])).toEqual([
            ["gauge:left", "provisioned"],
            ["gauge:right", "waiting_for_vehicle_unit"],
            ["hub", "needs_provisioning"]
        ]);
    });
});

describe("a unit whose stored configuration faulted at boot (D-087)", () => {
    it("puts its record back to needing provisioning, and offers the unit for its own record only", () => {
        const left = { ...provisioned_gauge("left", "02aaaaaaaaaa"), in_provisioned_hub_roster: true };
        const right = record("right", "gauge");
        const faulted = attached("faulted", "gauge", { relation: "faulted", record_name: "left" }, {
            provisioning_state: "faulted",
            device_id_hex: left.device_id_hex,
            project_id_hex: PROJECT_ID,
            factory_mac_hex: "02aaaaaaaaaa",
            project_revision: 1
        });
        const wizard = build_wizard(project([left, right, record("hub", "hub", { needs_provisioning: false })]), [faulted]);
        const step = wizard.steps.find((candidate) => candidate.key === "gauge:left");
        expect(step).toMatchObject({ status: "needs_provisioning", status_label: "Configuration fault: provision again" });
        expect(step?.candidates[0]).toMatchObject({ device_handle: "faulted", eligible: true });
        expect(step?.candidates[0]?.reason).toContain("Configuration fault: provision again");
        expect(wizard.complete).toBe(false);
        const for_right = wizard.steps.find((candidate) => candidate.key === "gauge:right")?.candidates[0];
        expect(for_right).toMatchObject({ eligible: false, reason: "It is left in this project, not right." });
    });
});

describe("which attached unit may be provisioned onto a record", () => {
    it("offers a factory unit or the record's own unit, and says why every other one is refused", () => {
        const left = provisioned_gauge("left", "02aaaaaaaaaa");
        const right = record("right", "gauge");
        const discovered = [
            attached("own", "gauge", { relation: "this_project", record_name: "left" },
                { device_id_hex: left.device_id_hex, project_id_hex: PROJECT_ID, factory_mac_hex: "02aaaaaaaaaa" }),
            attached("fresh", "gauge", {}, { pending_transaction_id_hex: "ee".repeat(16) }),
            attached("foreign", "gauge", { relation: "other_project" }, { device_id_hex: "11".repeat(16), project_id_hex: "99".repeat(16) }),
            attached("busy", "gauge", { busy: true }),
            attached("old", "gauge", { compatibility: { compatible: false, console_major: 1, console_minor: 0, device_major: 2, device_minor: 0 } }),
            attached("hub", "hub")
        ];
        const wizard = build_wizard(project([left, right]), discovered);
        const by_record = new Map(wizard.steps.map((step) => [step.key, new Map(step.candidates.map((c) => [c.device_handle, c]))]));

        const for_left = by_record.get("gauge:left");
        expect(for_left?.get("own")?.eligible).toBe(true);
        // A factory unit for a record that already lives on another MAC is a replace, not a provision.
        expect(for_left?.get("fresh")).toMatchObject({ eligible: false });
        expect(for_left?.get("fresh")?.reason).toContain("replace it");

        const for_right = by_record.get("gauge:right");
        expect(for_right?.get("own")).toMatchObject({ eligible: false, reason: "It is left in this project, not right." });
        expect(for_right?.get("fresh")).toMatchObject({ eligible: true });
        // D-088: a transaction the record does not name is discarded unasked, and the note says so.
        expect(for_right?.get("fresh")?.reason).toContain("discards it and starts over");
        expect(for_right?.get("fresh")?.reason).not.toContain("asked");
        expect(for_right?.get("foreign")?.reason).toContain("prov_a, prov_b, prov_stage");
        expect(for_right?.get("busy")?.reason).toContain("Busy");
        expect(for_right?.get("old")?.reason).toContain("another product-protocol major");
        // Only units of the step's kind are offered at all.
        expect(for_right?.has("hub")).toBe(false);
        expect(by_record.get("hub")?.get("hub")?.eligible).toBe(true);
    });
});

describe("a unit holding an unfinished transaction", () => {
    it("says the record's own is resumed, and any other is discarded without asking (D-088)", () => {
        const mine = "ab".repeat(16);
        const left = record("left", "gauge", { pending_transaction_id_hex: mine });
        const right = record("right", "gauge");
        const discovered = [attached("fresh", "gauge", {}, { pending_transaction_id_hex: mine })];
        const wizard = build_wizard(project([left, right]), discovered);
        const reason_for = (key: string): string | null | undefined =>
            wizard.steps.find((step) => step.key === key)?.candidates[0]?.reason;
        expect(reason_for("gauge:left")).toContain("resumes it");
        expect(reason_for("gauge:right")).toContain("discards it and starts over");
    });
});

describe("add, replace and remove", () => {
    it("names each change's revision and which devices then need provisioning", () => {
        const hub = record("hub", "hub", { provisioned_revision: 2, needs_provisioning: false });
        const left = provisioned_gauge("left", "021111111111");
        const before = project([left, hub], 2);

        const added = describe_project_change("add_gauge", "right", before,
            project([left, record("right", "gauge"), { ...hub, needs_provisioning: true }], 3));
        expect(added.headline).toContain("Revision 2 → 3");
        expect(added.needing_provisioning).toEqual(["Gauge right", "Hub"]);

        const bridge = describe_project_change("add_bridge", "b", before, project([left, hub, record("b", "bridge")], 2));
        expect(bridge.headline).toContain("Revision stays 2");
        expect(bridge.needing_provisioning).toEqual(["Bridge b"]);

        const replaced = describe_project_change("replace_gauge", "left", before,
            project([record("left", "gauge"), { ...hub, needs_provisioning: true }], 3));
        expect(replaced.headline).toContain("new ID, pair root and address");
        // D-086 (1): the outgoing unit keeps the old key, so a replace rotates it as a removal does.
        expect(replaced.headline).toContain("The broadcast key was rotated, so every device needs provisioning.");
        expect(replaced.needing_provisioning).toEqual(["Gauge left", "Hub"]);

        const removed = describe_project_change("remove_device", "left", before, project([{ ...hub, needs_provisioning: true }], 3));
        expect(removed.headline).toContain("Removed Gauge left. Revision 2 → 3");
        expect(removed.headline).toContain("broadcast key was rotated");
        expect(removed.needing_provisioning).toEqual(["Hub"]);

        // Before the Hub's first provisioning it has no record, and is still named.
        expect(describe_project_change("add_gauge", "left", project([], 1), project([record("left", "gauge")], 2)).needing_provisioning)
            .toEqual(["Gauge left", "Hub (not provisioned yet)"]);
    });
});
