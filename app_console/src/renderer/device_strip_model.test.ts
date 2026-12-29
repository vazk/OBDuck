// The header's device strip as a view model: one item per record of the open project, its dot's
// state from the last scan, the wizard's status and the Hub's status report, without a window.

import { describe, expect, it } from "vitest";

import type { DeviceSummary, DiscoveredDevice, HubStatus, ProjectSummary } from "../ipc/console_ipc";
import { device_strip } from "./device_strip_model";
import type { StripContext, StripItem } from "./device_strip_model";

const HUB_ID = "aa".repeat(16);
const GAUGE_ID = "1f".repeat(16);
const BRIDGE_ID = "2e".repeat(16);

const record = (name: string, role: DeviceSummary["role"], device_id_hex: string, change: Partial<DeviceSummary> = {}): DeviceSummary => ({
    name,
    role,
    device_id_hex,
    factory_mac_hex: "021122334455",
    hardware: role === "gauge" ? "gauge-143" : "rev-a",
    logical_address: role === "gauge" ? 0x20 : null,
    provisioned_revision: 4,
    needs_provisioning: false,
    in_hub_roster: role === "gauge",
    in_provisioned_hub_roster: role === "gauge",
    pending_transaction_id_hex: null,
    ...change
});

const project = (devices: DeviceSummary[]): ProjectSummary => ({
    directory: "/projects/sti",
    name: "STI",
    project_id_hex: "bb".repeat(16),
    console_id_hex: "cc".repeat(16),
    project_revision: 4,
    hub_device_id_hex: HUB_ID,
    espnow_channel: 6,
    secret_store_kind: "os-protected",
    secret_store_backend: "fake",
    dictionary: { name: "obduck_mvp", sha256_hex: "dd".repeat(32) },
    display_brightness_percent: null,
    devices
});

const IN_STEP = project([
    record("hub", "hub", HUB_ID),
    record("left-pillar", "gauge", GAUGE_ID),
    record("bench", "bridge", BRIDGE_ID)
]);

const unit = (
    handle: string,
    role: "hub" | "gauge" | "bridge" | null,
    device_id_hex: string,
    change: Partial<DiscoveredDevice> = {},
    hello: Partial<NonNullable<DiscoveredDevice["hello"]>> = {}
): DiscoveredDevice => ({
    device_handle: handle,
    usb: { device_key: handle, vendor_id: "303a", product_id: "4001", serial_number: handle, has_stable_key: true, port_path: `/dev/${handle}`, port_paths: [`/dev/${handle}`] },
    identification: "product",
    busy: false,
    hello: {
        role,
        device_kind: role === "hub" ? 1 : role === "gauge" ? 2 : 3,
        hardware: role === "gauge" ? "gauge-143" : "rev-a",
        firmware: "0.4.0",
        provisioning_state: device_id_hex === "" ? "factory" : "provisioned",
        factory_mac_hex: "021122334455",
        device_id_hex,
        project_id_hex: device_id_hex === "" ? "" : "bb".repeat(16),
        project_revision: device_id_hex === "" ? 0 : 4,
        pending_transaction_id_hex: "",
        max_bundle_bytes: 8192,
        ...hello
    },
    compatibility: { compatible: true, console_major: 1, console_minor: 0, device_major: 1, device_minor: 0 },
    relation: device_id_hex === "" ? "factory" : "this_project",
    // A unit of this project names its record; the tests that need a name give the right one.
    record_name: device_id_hex === "" ? null : "its-record",
    ...change
});

const ALL_ATTACHED = [
    unit("usb-1", "hub", HUB_ID, { record_name: "hub" }),
    unit("usb-2", "gauge", GAUGE_ID, { record_name: "left-pillar" }),
    unit("usb-3", "bridge", BRIDGE_ID, { record_name: "bench" })
];

const hub_status = (change: Partial<HubStatus> = {}): HubStatus => ({
    project_id_hex: "bb".repeat(16),
    project_matches: true,
    hub_device_id_hex: HUB_ID,
    project_revision: 4,
    console_project_revision: 4,
    state_revision: 0,
    boot_nonce_known: true,
    boot_tag: "1a2b3c4d",
    can_mode: "listen_only",
    can_mode_value: 0,
    streaming: true,
    logging: false,
    storage_fault: false,
    configuration_fault: false,
    last_error: 0,
    dictionary_sha256_hex: "dd".repeat(32),
    dictionary_matches: true,
    fw_version: "0.4.0",
    uptime_us: 1_000_000,
    telemetry_plan: { plan_id: 1, name: "powertrain" },
    ...change
});

const context = (
    open: ProjectSummary | null,
    devices: DiscoveredDevice[],
    generation = 1,
    hub: StripContext["hub"] = { device_handle: null, status: null }
): StripContext => ({ project: open, discovery: { generation, devices }, hub });

const item = (strip: ReturnType<typeof device_strip>, key: string): StripItem => {
    const found = strip.items.find((candidate) => candidate.key === key);
    if (found === undefined) {
        throw new Error(`no strip item ${key}`);
    }
    return found;
};

const tone_of = (open: ProjectSummary, devices: DiscoveredDevice[], key: string, hub: StripContext["hub"] = { device_handle: null, status: null }): StripItem =>
    item(device_strip(context(open, devices, 1, hub)), key);

describe("the device strip with a project open", () => {
    it("has one item per record, the Hub first, then each Gauge, then each Bridge, named and locating its record", () => {
        const strip = device_strip(context(IN_STEP, [], 0));
        expect(strip.title).toBe("Devices of STI");
        expect(strip.items.map((entry) => [entry.key, entry.role, entry.label, entry.accessible_name])).toEqual([
            ["hub", "hub", "Hub", "Hub"],
            ["gauge:left-pillar", "gauge", "left-pillar", "Gauge left-pillar"],
            ["bridge:bench", "bridge", "bench", "Bridge bench"]
        ]);
        expect(strip.items[1]?.target).toEqual({ kind: "record", key: "gauge:left-pillar" });
        expect(strip.empty_text).toBeNull();
    });

    it("shows the reserved Hub before its record exists", () => {
        const strip = device_strip(context(project([record("left-pillar", "gauge", GAUGE_ID)]), [], 1));
        expect(strip.items[0]).toMatchObject({ key: "hub", tone: "neutral", state: "Not attached" });
        expect(strip.items[0]?.detail).toContain("Not provisioned yet: its ID is reserved");
    });

    it("is grey before a scan, and grey for a record no scanned unit answers for", () => {
        expect(device_strip(context(IN_STEP, [], 0)).items.every((entry) => entry.tone === "neutral" && entry.state === "Not scanned yet")).toBe(true);
        // A factory unit carries no ID, so it is no record's unit yet.
        const strip = device_strip(context(IN_STEP, [unit("usb-9", "gauge", "")]));
        expect(item(strip, "gauge:left-pillar")).toMatchObject({ tone: "neutral", state: "Not attached", link: null, device_handle: null });
        expect(item(strip, "gauge:left-pillar").detail).toContain("The last scan found no unit answering with its ID");
    });

    it("is green for an attached unit in step with the project", () => {
        const strip = device_strip(context(IN_STEP, ALL_ATTACHED, 1, { device_handle: "usb-1", status: hub_status() }));
        expect(strip.items.map((entry) => entry.tone)).toEqual(["good", "good", "good"]);
        expect(item(strip, "gauge:left-pillar")).toMatchObject({
            state: "Attached and in step",
            detail: "Provisioned at revision 4, the project's. On /dev/usb-2.",
            // Attached over USB: a click opens that unit's row.
            link: "usb",
            device_handle: "usb-2"
        });
    });

    it("is amber for an attached unit that needs provisioning", () => {
        const behind = project([record("hub", "hub", HUB_ID), record("left-pillar", "gauge", GAUGE_ID, { needs_provisioning: true })]);
        const needing = tone_of(behind, ALL_ATTACHED, "gauge:left-pillar");
        expect(needing).toMatchObject({ tone: "warn", state: "Attached, needs attention" });
        expect(needing.detail).toContain("Needs provisioning.");

        const pending = tone_of(IN_STEP, [unit("usb-2", "gauge", GAUGE_ID, {}, { pending_transaction_id_hex: "ab".repeat(16) })], "gauge:left-pillar");
        expect(pending.tone).toBe("warn");
        expect(pending.detail).toContain("It holds an unfinished provisioning transaction.");

        const old = tone_of(IN_STEP, [unit("usb-2", "gauge", GAUGE_ID, {}, { project_revision: 3 })], "gauge:left-pillar");
        expect(old.tone).toBe("warn");
        expect(old.detail).toContain("It holds revision 3; the project provisioned it at 4.");

        const factory = tone_of(IN_STEP, [unit("usb-2", "gauge", GAUGE_ID, {}, { provisioning_state: "factory" })], "gauge:left-pillar");
        expect(factory.tone).toBe("warn");
        expect(factory.detail).toContain("Factory-fresh");
    });

    it("is amber for another note the cards show: a Gauge waiting for its vehicle unit, a Hub behind the project", () => {
        const waiting = project([record("hub", "hub", HUB_ID), record("left-pillar", "gauge", GAUGE_ID, { in_provisioned_hub_roster: false })]);
        const gauge = tone_of(waiting, ALL_ATTACHED, "gauge:left-pillar");
        expect(gauge.tone).toBe("warn");
        expect(gauge.detail).toContain("Waiting for vehicle unit.");

        const hub = tone_of(IN_STEP, ALL_ATTACHED, "hub", { device_handle: "usb-1", status: hub_status({ project_revision: 3 }) });
        expect(hub.tone).toBe("warn");
        expect(hub.detail).toContain("Its status says it holds revision 3; the project is at 4.");
    });

    it("is red for an attached unit that is faulted, by its relation, its Hello or its status", () => {
        const by_relation = tone_of(IN_STEP, [unit("usb-2", "gauge", GAUGE_ID, { relation: "faulted", record_name: "left-pillar" })], "gauge:left-pillar");
        expect(by_relation).toMatchObject({ tone: "bad", state: "Attached, faulted" });
        expect(by_relation.detail).toContain("Configuration fault: provision again.");

        const by_hello = tone_of(IN_STEP, [unit("usb-2", "gauge", GAUGE_ID, {}, { provisioning_state: "faulted" })], "gauge:left-pillar");
        expect(by_hello.tone).toBe("bad");

        const storage = tone_of(IN_STEP, ALL_ATTACHED, "hub", { device_handle: "usb-1", status: hub_status({ storage_fault: true }) });
        expect(storage.tone).toBe("bad");
        expect(storage.detail).toContain("storage fault");
        const configuration = tone_of(IN_STEP, ALL_ATTACHED, "hub", { device_handle: "usb-1", status: hub_status({ configuration_fault: true }) });
        expect(configuration.tone).toBe("bad");
        expect(configuration.detail).toContain("configuration fault");

        // A status read from another unit's handle says nothing about this one.
        expect(tone_of(IN_STEP, ALL_ATTACHED, "hub", { device_handle: "usb-7", status: hub_status({ storage_fault: true }) }).tone).toBe("good");
    });

    it("is red for a unit claiming the record's ID with the wrong kind or the wrong hardware", () => {
        const wrong_kind = tone_of(IN_STEP, [unit("usb-2", "bridge", GAUGE_ID)], "gauge:left-pillar");
        expect(wrong_kind).toMatchObject({ tone: "bad", state: "Wrong unit" });
        expect(wrong_kind.detail).toContain("a Bridge answers with this record's device ID.");

        const unknown_kind = tone_of(IN_STEP, [unit("usb-2", null, GAUGE_ID)], "gauge:left-pillar");
        expect(unknown_kind.detail).toContain("a unit of unknown kind");

        const wrong_hardware = tone_of(IN_STEP, [unit("usb-2", "gauge", GAUGE_ID, {}, { hardware: "gauge-175" })], "gauge:left-pillar");
        expect(wrong_hardware).toMatchObject({ tone: "bad", state: "Wrong unit" });
        expect(wrong_hardware.detail).toContain("It reports hardware gauge-175; the record says gauge-143.");

        // The wrong claimant is shown even beside the record's own unit.
        expect(tone_of(IN_STEP, [unit("usb-2", "gauge", GAUGE_ID), unit("usb-5", "hub", GAUGE_ID)], "gauge:left-pillar").tone).toBe("bad");
    });
});

describe("the device strip with no project open", () => {
    it("says nothing was scanned, or nothing was found", () => {
        expect(device_strip(context(null, [], 0))).toMatchObject({ title: "Attached units", items: [], empty_text: "Not scanned" });
        const silent = unit("usb-1", "hub", "", { identification: "silent", hello: null });
        expect(device_strip(context(null, [silent])).empty_text).toBe("No OBDuck unit found");
    });

    it("shows each unit the scan identified by its kind, without a name, green, and locates its card", () => {
        const strip = device_strip(context(null, [
            unit("usb-1", "hub", "", { relation: "no_project" }),
            unit("usb-2", "gauge", GAUGE_ID, { relation: "no_project" }),
            unit("usb-3", null, ""),
            unit("usb-4", "bridge", "", { identification: "incompatible", hello: null }),
            unit("usb-5", "bridge", "", { relation: "no_project" })
        ]));
        expect(strip.items.map((entry) => [entry.label, entry.tone, entry.state])).toEqual([
            ["Hub", "good", "Identified"],
            ["Gauge", "good", "Identified"],
            ["Bridge", "good", "Identified"]
        ]);
        expect(strip.items[0]?.target).toEqual({ kind: "unit", device_handle: "usb-1" });
        expect(strip.items[0]).toMatchObject({ link: "usb", device_handle: "usb-1" });
        expect(strip.items[0]?.detail).toContain("Answered Hello on /dev/usb-1.");
        expect(strip.empty_text).toBeNull();
    });
});
