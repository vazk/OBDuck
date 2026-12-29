// What the operator reads: an IPC error in words, and a discovered device described.

import { describe, expect, it } from "vitest";

import type { DiscoveredDevice, IpcErrorCode } from "../ipc/console_ipc";
import { describe_device, device_row_summary, is_other_serial_port, NO_STABLE_KEY_WARNING, split_attached, split_discovered } from "./device_view";
import { describe_ipc_error, IPC_ERROR_WORDING, rejected_call_error } from "./error_wording";

/** Every code `console_ipc.ts` declares, written out so a code dropped from the wording is caught. */
const CONTRACT_CODES: IpcErrorCode[] = [
    "INVALID_REQUEST", "NO_PROJECT_OPEN", "PROJECT_EXISTS", "PROJECT_NOT_FOUND", "RELATIVE_PATH", "PROJECT_LOCKED", "PROJECT_INVALID", "INSIDE_REPOSITORY",
    "NEEDS_MIGRATION", "SECRET_STORE_UNAVAILABLE", "RECORD_CONFLICT", "UNKNOWN_DEVICE_HANDLE", "DEVICE_BUSY",
    "NOT_PRODUCT_PORT", "LINK_LOST", "VERSION_MISMATCH", "WRONG_DEVICE_KIND", "DEVICE_IDENTITY",
    "DEVICE_REFUSED", "BUNDLE_INVALID", "NOT_IN_PROJECT", "HUB_STATE_CHANGED", "NEEDS_STORAGE", "REQUEST_ID_CONFLICT",
    "COMMAND_UNANSWERED", "NO_LIVE_VIEW", "RECORDING_ACTIVE", "RECORDING_NOT_FOUND", "RECORDING_INVALID",
    "RECORDING_STORAGE", "DEVICE_NOT_ATTACHED", "LAYOUT_REFUSED", "LAYOUT_NOT_FOUND", "LAYOUT_STORAGE", "INSTALL_CANCELLED",
    "INTERNAL"
];

const device = (change: Partial<DiscoveredDevice>): DiscoveredDevice => ({
    device_handle: "usb-3",
    usb: { device_key: "k", vendor_id: "303a", product_id: "4001", serial_number: "S1", has_stable_key: true, port_path: "/dev/tty.usbmodem1", port_paths: [] },
    identification: "product",
    busy: false,
    hello: {
        role: "hub",
        device_kind: 1,
        hardware: "hub-rev-a",
        firmware: "0.3.0",
        provisioning_state: "factory",
        factory_mac_hex: "021122334455",
        device_id_hex: "",
        project_id_hex: "",
        project_revision: 0,
        pending_transaction_id_hex: "",
        max_bundle_bytes: 8192
    },
    compatibility: { compatible: true, console_major: 1, console_minor: 0, device_major: 1, device_minor: 2 },
    relation: "factory",
    record_name: null,
    ...change
});

describe("IPC errors in words", () => {
    it("has words for every contract code, and keeps the main process's message beside them", () => {
        expect(Object.keys(IPC_ERROR_WORDING).sort()).toEqual([...CONTRACT_CODES].sort());
        for (const code of CONTRACT_CODES) {
            const words = describe_ipc_error({ code, message: `rule for ${code}`, detail: null });
            expect(words.title.length).toBeGreaterThan(10);
            expect(words.advice.length).toBeGreaterThan(10);
            expect(words.title).not.toContain(code);
            expect(words.message).toBe(`rule for ${code}`);
        }
    });

    it("spells out each detail object", () => {
        expect(describe_ipc_error({
            code: "DEVICE_REFUSED",
            message: "CommitProvision refused",
            detail: { kind: "device_refused", stage: "CommitProvision", status: 3, detail_code: 23, human_detail: "CHANNEL_INVALID" }
        }).detail).toBe("Refused at CommitProvision, status 3, detail 23: CHANNEL_INVALID");
        expect(describe_ipc_error({
            code: "VERSION_MISMATCH",
            message: "major 2",
            detail: { kind: "version_mismatch", device_major: 2, device_minor: 1 }
        }).detail).toBe("The device speaks protocol 2.1");
        expect(describe_ipc_error({
            code: "REQUEST_ID_CONFLICT",
            message: "SetStreaming refused",
            detail: {
                kind: "hub_command", command: "set_streaming", request_id: 0x2a, status: 9, status_name: "REQUEST_ID_CONFLICT",
                detail_code: 0, detail_name: "NONE", human_detail: "", changed: null, hub_status: null
            }
        }).detail).toBe("Request 0000002a answered REQUEST_ID_CONFLICT (9), detail NONE (0)");
    });

    it("words a takeover of a stale lock cut short apart from a live holder, naming both files to remove (D-088)", () => {
        const lock_path = "/bench/sti/console.lock";
        const reclaim_path = "/bench/sti/console.lock.reclaim";
        const blocked = describe_ipc_error({
            code: "PROJECT_LOCKED",
            message: "the project's lock was left by a process that is gone",
            detail: { kind: "project_lock_reclaim_blocked", lock_path, reclaim_path }
        });
        expect(blocked.title).toBe("A previous Console stopped while taking over this project's stale lock");
        expect(blocked.title).not.toMatch(/has this project open/u);
        expect(blocked.advice).toContain(reclaim_path);
        expect(blocked.advice).toContain(lock_path);
        expect(blocked.advice).toMatch(/by hand/u);
        expect(blocked.advice).toMatch(/only when no other Console or provision_cli is running/u);
        expect(blocked.detail).toBe(`Files to remove by hand: ${reclaim_path} and ${lock_path}`);
        expect(blocked.message).toBe("the project's lock was left by a process that is gone");

        // A live holder keeps the plain words.
        const held = describe_ipc_error({ code: "PROJECT_LOCKED", message: "open in console (process 7)", detail: null });
        expect(held.title).toBe("Another Console or provision_cli has this project open");
        expect(held.advice).toBe(IPC_ERROR_WORDING.PROJECT_LOCKED.advice);
        expect(held.detail).toBeNull();
    });

    it("still says something for a code this Console does not know, and for a call that rejected", () => {
        const unknown = describe_ipc_error({ code: "SOMETHING_NEW" as IpcErrorCode, message: "m", detail: null });
        expect(unknown.title).toContain("SOMETHING_NEW");
        expect(rejected_call_error("devices_discover", new Error("no handler"))).toEqual({
            code: "INTERNAL",
            message: "the devices_discover call did not complete: no handler",
            detail: null
        });
    });
});

describe("a discovered device, described", () => {
    it("names each identification, the device's kind, firmware and protocol", () => {
        const hub = describe_device(device({}));
        expect(hub).toMatchObject({ title: "Hub", identification: { label: "Identified", tone: "good" } });
        expect(hub.compatibility).toMatchObject({ label: "Protocol 1.2", refused: false });
        expect(hub.facts).toEqual(expect.arrayContaining([["Firmware", "0.3.0"], ["Hardware", "hub-rev-a"], ["Kind", "Hub (1)"]]));
        expect(hub.relation.label).toBe("Factory-fresh: no identity yet");

        expect(describe_device(device({ identification: "slcan_only", hello: null, compatibility: null })))
            .toMatchObject({ title: "Hub (SLCAN interface)", identification: { label: "SLCAN only" } });
        expect(describe_device(device({ identification: "silent", hello: null, compatibility: null })).identification.label).toBe("Silent");
        expect(describe_device(device({ identification: "not_probed", hello: null, compatibility: null })).identification.explanation)
            .toContain("Probe other vendors");
        expect(describe_device(device({ identification: "not_probed", busy: true, hello: null, compatibility: null })).identification.label)
            .toBe("In use");
    });

    it("says why an incompatible device is refused, and what to update", () => {
        const newer = describe_device(device({
            identification: "incompatible",
            hello: null,
            compatibility: { compatible: false, console_major: 1, console_minor: 0, device_major: 2, device_minor: 0 }
        }));
        expect(newer.identification).toMatchObject({ label: "Incompatible", tone: "bad" });
        expect(newer.compatibility?.refused).toBe(true);
        expect(newer.compatibility?.explanation).toContain("product-protocol major 2, this Console speaks 1.0. Update the Console.");
        const older = describe_device(device({
            identification: "incompatible",
            compatibility: { compatible: false, console_major: 1, console_minor: 0, device_major: 0, device_minor: 9 }
        }));
        expect(older.compatibility?.explanation).toContain("Update the device firmware.");
    });

    it("warns visibly about a device with no stable USB key, a busy one, and one holding a transaction", () => {
        const model = describe_device(device({
            usb: { device_key: "loc-1", vendor_id: "303a", product_id: "1001", serial_number: null, has_stable_key: false, port_path: null, port_paths: [] },
            busy: true,
            relation: "other_project",
            hello: { ...device({}).hello!, pending_transaction_id_hex: "ab".repeat(16), project_id_hex: "99".repeat(16) }
        }));
        expect(model.warnings[0]).toBe(NO_STABLE_KEY_WARNING);
        expect(model.warnings).toHaveLength(3);
        expect(model.facts).toContainEqual(["Serial", "none"]);
        expect(model.relation).toMatchObject({ tone: "bad" });
        expect(model.relation.label).toContain("erasing its provisioning partitions (prov_a, prov_b, prov_stage) with esptool, never all of flash");
        // MVP firmware has no factory-reset gesture, so no text sends the operator looking for one.
        expect(IPC_ERROR_WORDING.DEVICE_IDENTITY.advice).toContain("prov_stage");
        expect(IPC_ERROR_WORDING.DEVICE_IDENTITY.advice).toContain("NVS holds the radio epoch");
        expect(JSON.stringify(IPC_ERROR_WORDING)).not.toContain("gesture");
        expect(describe_device(device({ relation: "this_project", record_name: "left" })).relation.label).toBe("In this project as left");
    });

    it("shows a unit whose stored configuration faulted at boot as needing provisioning again, never as healthy", () => {
        const model = describe_device(device({
            relation: "faulted",
            record_name: "left",
            hello: { ...device({}).hello!, provisioning_state: "faulted", device_id_hex: "10".repeat(16), project_id_hex: "a0".repeat(16) }
        }));
        expect(model.relation).toEqual({ label: "Configuration fault: provision again (left)", tone: "warn" });
        expect(model.facts).toContainEqual(["State", "faulted"]);
    });
});

describe("serial ports that are not USB devices", () => {
    const bluetooth = (path: string, handle: string): DiscoveredDevice => device({
        device_handle: handle,
        usb: { device_key: `path:${path}`, vendor_id: null, product_id: null, serial_number: null, has_stable_key: false, port_path: null, port_paths: [path] },
        identification: "not_probed",
        hello: null,
        compatibility: null,
        relation: "no_project"
    });

    it("folds every port with no USB vendor ID into one sorted list of paths, and keeps a card for each USB device", () => {
        const ftdi = device({ device_handle: "usb-2", usb: { ...device({}).usb, vendor_id: "0403", port_path: null }, identification: "not_probed", hello: null, compatibility: null });
        const hub = device({});
        const { cards, other_ports } = split_discovered([
            bluetooth("/dev/tty.BoseQC45", "usb-4"),
            hub,
            bluetooth("/dev/tty.Bluetooth-Incoming-Port", "usb-1"),
            ftdi
        ]);
        expect(cards).toEqual([hub, ftdi]);
        expect(other_ports).toEqual(["/dev/tty.Bluetooth-Incoming-Port", "/dev/tty.BoseQC45"]);
        expect(split_discovered([hub]).other_ports).toEqual([]);
        // Another vendor's USB device keeps its card and its "Probe other vendors" words.
        expect(describe_device(ftdi)).toMatchObject({ title: "Unidentified USB device", identification: { label: "Not probed" } });
        expect(describe_device(ftdi).identification.explanation).toContain("Probe other vendors");
    });

    it("never calls a port with no USB vendor ID a USB device, nor warns that it lacks a USB serial number", () => {
        const model = describe_device(bluetooth("/dev/tty.BoseQC45", "usb-4"));
        expect(model.title).toBe("Serial port, not USB");
        expect(model.identification).toMatchObject({ label: "Not USB", tone: "neutral" });
        expect(model.facts).toEqual([["Ports", "/dev/tty.BoseQC45"]]);
        expect(model.warnings).toEqual([]);
        expect(is_other_serial_port(bluetooth("/dev/tty.BoseQC45", "usb-4"))).toBe(true);
        // One that answered Hello is a card whatever its vendor ID.
        expect(is_other_serial_port(device({ usb: { ...device({}).usb, vendor_id: null } }))).toBe(false);
    });
});

describe("attached-device rows", () => {
    const bluetooth = (path: string, handle: string): DiscoveredDevice => device({
        device_handle: handle,
        usb: { device_key: path, vendor_id: null, product_id: null, serial_number: null, has_stable_key: false, port_path: null, port_paths: [path] },
        identification: "not_probed",
        hello: null,
        compatibility: null,
        relation: "no_project"
    });

    it("shows OBDuck units and silent Espressif devices, and keeps other vendors and non-USB ports behind the toggle", () => {
        const hub = device({});
        const silent = device({ device_handle: "usb-5", identification: "silent", hello: null, compatibility: null, relation: "no_project" });
        const ftdi = device({ device_handle: "usb-2", usb: { ...device({}).usb, vendor_id: "0403" }, identification: "not_probed", hello: null, compatibility: null });
        const split = split_attached([bluetooth("/dev/tty.BoseQC45", "usb-4"), ftdi, hub, silent]);
        expect(split.rows).toEqual([hub, silent]);
        expect(split.hidden_rows).toEqual([ftdi]);
        expect(split.hidden_ports).toEqual(["/dev/tty.BoseQC45"]);
        // A busy device is shown, whatever answered.
        const busy = device({ device_handle: "usb-6", usb: { ...device({}).usb, vendor_id: "0403" }, identification: "not_probed", hello: null, compatibility: null, busy: true });
        expect(split_attached([busy]).rows).toEqual([busy]);
    });

    it("collapses a device to its icon, name, role, state and port", () => {
        expect(device_row_summary(device({}))).toEqual({
            role: "hub", name: "Hub", role_label: "Hub", state: { label: "Factory-fresh", tone: "neutral" }, port: "/dev/tty.usbmodem1"
        });
        const gauge = device({ relation: "this_project", record_name: "left-pillar", hello: { ...device({}).hello!, role: "gauge" } });
        expect(device_row_summary(gauge)).toMatchObject({ role: "gauge", name: "left-pillar", role_label: "Gauge", state: { label: "This project", tone: "good" } });
        expect(device_row_summary(device({ relation: "other_project" })).state).toEqual({ label: "Another project", tone: "bad" });
        expect(device_row_summary(device({ busy: true })).state).toEqual({ label: "In use", tone: "neutral" });
        const silent = device({ identification: "silent", hello: null, compatibility: null, relation: "no_project" });
        expect(device_row_summary(silent)).toMatchObject({ role: null, role_label: "Unknown", state: { label: "Silent", tone: "warn" } });
        expect(device_row_summary(bluetooth("/dev/tty.BoseQC45", "usb-4")).port).toBe("/dev/tty.BoseQC45");
    });
});
