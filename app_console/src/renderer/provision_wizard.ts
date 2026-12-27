// The provisioning wizard's rules, as a view model built from the open project and the last
// discovery. No DOM, no IPC: the controller asks it what is allowed, and the view draws it.
//
// The order is MVP step 6's: Gauges first, Hub last. A Gauge's MAC reaches the project when the
// Gauge is provisioned, and the Hub's roster carries that MAC, so the Hub waits until no Gauge
// needs provisioning and at least one Gauge is in its roster (a Hub's roster must hold one). A
// provisioned Gauge shows "Waiting for vehicle unit" until the configuration the Hub was last
// provisioned with admits it (`in_provisioned_hub_roster`), so a Gauge the Hub already lists is
// not shown waiting because the Hub needs provisioning for another one. "Hub last" is the wizard's
// order, not a protocol limit, and a Bridge (not in the roster, D-069) may go at any time.
//
// Which attached unit may be provisioned onto which record follows the rules the main process
// enforces (`provision_flow.ts`), so the operator sees why a unit is refused before asking:
// another kind, another protocol major, another project, another record's unit, or a factory
// unit offered for a record that already lives on a different MAC (that is a replace).

import type { DeviceRoleName, DeviceSummary, DiscoveredDevice, ProjectSummary } from "../ipc/console_ipc";
import { ROLE_TITLES } from "./device_view";

export type StepStatus = "needs_provisioning" | "waiting_for_vehicle_unit" | "provisioned" | "not_yet_provisioned";

export const WAITING_FOR_VEHICLE_UNIT = "Waiting for vehicle unit";

/** D-087: an attached unit whose stored configuration failed validation at boot. */
export const CONFIGURATION_FAULT = "Configuration fault: provision again";

export interface WizardCandidate {
    device_handle: string;
    label: string;
    eligible: boolean;
    /** Why not, or a note the operator should see before going ahead. */
    reason: string | null;
}

export interface WizardStep {
    /** Stable key for the view: the role and record name. */
    key: string;
    role: DeviceRoleName;
    /** The record's name; "hub" for the Hub, whose record is bound to the reserved ID. */
    record_name: string;
    title: string;
    status: StepStatus;
    status_label: string;
    /** Set when the step may not run yet, and why. */
    blocked_reason: string | null;
    logical_address: number | null;
    candidates: WizardCandidate[];
}

export interface WizardModel {
    /** Gauges, then Bridges, then the Hub, always last. */
    steps: WizardStep[];
    hub_blocked_reason: string | null;
    /** The first step that still needs doing, in order. */
    next_step_key: string | null;
    complete: boolean;
    summary: string;
}

export const HUB_RECORD_NAME = "hub";

/** A device record's stable key in the window: its wizard step, its row, its strip item. The Hub
 * has one record, bound to the reserved ID, so its key is its role alone. */
export const record_key = (role: DeviceRoleName, name: string): string => (role === "hub" ? "hub" : `${role}:${name}`);

const short_hex = (hex: string): string => (hex.length > 12 ? `${hex.slice(0, 8)}…${hex.slice(-4)}` : hex);

export const display_name = (device: Pick<DeviceSummary, "name" | "role">): string =>
    device.role === "hub" ? "Hub" : `${ROLE_TITLES[device.role]} ${device.name}`;

const address_text = (address: number): string => `0x${address.toString(16).padStart(2, "0")}`;

/** Why the Hub may not be provisioned yet, or null when it may. */
export const hub_blocked_reason = (project: ProjectSummary): string | null => {
    const gauges = project.devices.filter((device) => device.role === "gauge");
    const waiting = gauges.filter((gauge) => gauge.needs_provisioning);
    if (waiting.length > 0) {
        return `Provision ${waiting.map(display_name).join(", ")} first: Gauges first, Hub last. ` +
            "The Hub's roster carries each Gauge's MAC, which the project learns when that Gauge is provisioned.";
    }
    if (!gauges.some((gauge) => gauge.in_hub_roster)) {
        return "Add and provision at least one Gauge first: a Hub's roster must hold one.";
    }
    return null;
};

/**
 * A provisioned Gauge waits for the vehicle unit until the configuration the Hub was last
 * provisioned with admits it. A Hub that needs provisioning for another Gauge's sake still admits
 * every Gauge it already lists, so the Hub's own state is not the question.
 */
const gauge_status = (gauge: DeviceSummary, faulted: ReadonlySet<string>): [StepStatus, string] => {
    if (faulted.has(gauge.device_id_hex)) {
        return ["needs_provisioning", CONFIGURATION_FAULT];
    }
    if (gauge.needs_provisioning) {
        return ["needs_provisioning", gauge.pending_transaction_id_hex === null
            ? "Needs provisioning"
            : "Needs provisioning: an unfinished transaction will resume"];
    }
    if (!gauge.in_provisioned_hub_roster) {
        return ["waiting_for_vehicle_unit", WAITING_FOR_VEHICLE_UNIT];
    }
    return ["provisioned", `Provisioned at revision ${String(gauge.provisioned_revision)}`];
};

const other_status = (record: DeviceSummary | undefined, role: DeviceRoleName, faulted: ReadonlySet<string>): [StepStatus, string] => {
    if (record === undefined) {
        return ["not_yet_provisioned", role === "hub" ? "Not provisioned yet: its ID is reserved" : "Not provisioned yet"];
    }
    if (faulted.has(record.device_id_hex)) {
        return ["needs_provisioning", CONFIGURATION_FAULT];
    }
    if (record.needs_provisioning) {
        return ["needs_provisioning", record.pending_transaction_id_hex === null
            ? "Needs provisioning"
            : "Needs provisioning: an unfinished transaction will resume"];
    }
    return ["provisioned", `Provisioned at revision ${String(record.provisioned_revision)}`];
};

/** Whether this attached unit may be provisioned onto this record, and why not. */
const candidate_for = (
    device: DiscoveredDevice,
    role: DeviceRoleName,
    record_name: string,
    target_device_id_hex: string | null,
    target_mac_hex: string | null,
    record_pending_hex: string | null
): WizardCandidate | null => {
    const hello = device.hello;
    if (device.identification !== "product" || hello === null || hello.role !== role) {
        return null;
    }
    const label = `${ROLE_TITLES[role]} on ${device.usb.port_path ?? device.device_handle}` +
        (device.usb.serial_number === null ? " (no USB serial)" : ` · serial ${device.usb.serial_number}`);
    const refuse = (reason: string): WizardCandidate => ({ device_handle: device.device_handle, label, eligible: false, reason });
    const target = role === "hub" ? "the Hub" : record_name;

    if (device.busy) {
        return refuse("Busy: another operation holds it.");
    }
    if (device.compatibility !== null && !device.compatibility.compatible) {
        return refuse("Refused: it speaks another product-protocol major.");
    }
    if (device.relation === "other_project") {
        return refuse("It belongs to another project; to recover it, erase its provisioning partitions (prov_a, prov_b, prov_stage) with esptool, never all of flash: NVS holds the radio epoch.");
    }
    // A faulted unit keeps its IDs (D-086), so it is still only its own record's.
    if ((device.relation === "this_project" || device.relation === "faulted") && hello.device_id_hex !== "" &&
        hello.device_id_hex !== target_device_id_hex) {
        return refuse(device.record_name === null
            ? "It holds an ID this project no longer has; to recover it, erase its provisioning partitions (prov_a, prov_b, prov_stage) with esptool, never all of flash: NVS holds the radio epoch."
            : `It is ${device.record_name} in this project, not ${target}.`);
    }
    if ((device.relation === "factory" || (device.relation === "faulted" && hello.device_id_hex === "")) &&
        role !== "hub" && target_mac_hex !== null && target_mac_hex !== hello.factory_mac_hex) {
        return refuse(`${record_name} already lives on the unit with MAC ${target_mac_hex}; replace it to put this unit in its place.`);
    }
    const notes: string[] = [];
    if (device.relation === "faulted") {
        notes.push(`${CONFIGURATION_FAULT}: its stored configuration failed validation at boot, so it runs nothing.`);
    }
    // D-088: only this Console has the project open, so a transaction its record does not name
    // was left by a crash or a lost record, and provisioning discards it without asking.
    const pending = hello.pending_transaction_id_hex;
    if (pending !== "" && pending === record_pending_hex) {
        notes.push(`It holds this record's unfinished transaction ${short_hex(pending)}; provisioning resumes it if the bundle is unchanged.`);
    } else if (pending !== "") {
        notes.push(`It holds an unfinished transaction ${short_hex(pending)} this project did not write down; provisioning discards it and starts over. Its active configuration is not touched.`);
    }
    return { device_handle: device.device_handle, label, eligible: true, reason: notes.length === 0 ? null : notes.join(" ") };
};

const candidates_for = (
    devices: readonly DiscoveredDevice[],
    role: DeviceRoleName,
    record_name: string,
    target_device_id_hex: string | null,
    target_mac_hex: string | null,
    record_pending_hex: string | null
): WizardCandidate[] =>
    devices.flatMap((device) => {
        const candidate = candidate_for(device, role, record_name, target_device_id_hex, target_mac_hex, record_pending_hex);
        return candidate === null ? [] : [candidate];
    });

export const build_wizard = (project: ProjectSummary, devices: readonly DiscoveredDevice[]): WizardModel => {
    const hub = project.devices.find((device) => device.role === "hub");
    const steps: WizardStep[] = [];
    // The records whose attached unit reports FAULTED: never shown provisioned (D-087).
    const faulted = new Set(devices.flatMap((device) =>
        device.relation === "faulted" && device.hello !== null && device.hello.device_id_hex !== "" ? [device.hello.device_id_hex] : []));

    for (const gauge of project.devices.filter((device) => device.role === "gauge")) {
        const [status, status_label] = gauge_status(gauge, faulted);
        steps.push({
            key: record_key("gauge", gauge.name),
            role: "gauge",
            record_name: gauge.name,
            title: display_name(gauge),
            status,
            status_label,
            blocked_reason: null,
            logical_address: gauge.logical_address,
            candidates: candidates_for(devices, "gauge", gauge.name, gauge.device_id_hex, gauge.factory_mac_hex, gauge.pending_transaction_id_hex)
        });
    }
    for (const bridge of project.devices.filter((device) => device.role === "bridge")) {
        const [status, status_label] = other_status(bridge, "bridge", faulted);
        steps.push({
            key: record_key("bridge", bridge.name),
            role: "bridge",
            record_name: bridge.name,
            title: display_name(bridge),
            status,
            status_label,
            blocked_reason: null,
            logical_address: null,
            candidates: candidates_for(devices, "bridge", bridge.name, bridge.device_id_hex, bridge.factory_mac_hex, bridge.pending_transaction_id_hex)
        });
    }
    const blocked = hub_blocked_reason(project);
    const [hub_status, hub_label] = other_status(hub, "hub", faulted);
    steps.push({
        key: record_key("hub", HUB_RECORD_NAME),
        role: "hub",
        record_name: HUB_RECORD_NAME,
        title: "Hub",
        status: hub_status,
        status_label: hub_label,
        blocked_reason: blocked,
        logical_address: null,
        candidates: candidates_for(devices, "hub", HUB_RECORD_NAME, project.hub_device_id_hex, null, hub?.pending_transaction_id_hex ?? null)
    });

    const todo = steps.filter((step) => step.status === "needs_provisioning" || step.status === "not_yet_provisioned");
    const next = todo.find((step) => step.blocked_reason === null) ?? null;
    const has_gauges = steps.some((step) => step.role === "gauge");
    let summary: string;
    if (!has_gauges) {
        summary = "Add a Gauge record to begin: Gauges first, Hub last.";
    } else if (todo.length === 0) {
        summary = `Every device holds what revision ${String(project.project_revision)} says.`;
    } else {
        summary = `${String(todo.length)} of ${String(steps.length)} need provisioning.` +
            (next === null ? "" : ` Next: ${next.title}.`);
    }
    return { steps, hub_blocked_reason: blocked, next_step_key: next?.key ?? null, complete: todo.length === 0, summary };
};

/** A step's address, for display. */
export const step_address_text = (step: WizardStep): string | null =>
    step.logical_address === null ? null : `address ${address_text(step.logical_address)}`;

// --- add, replace, remove ----------------------------------------------------------------------

export type ProjectChangeKind = "add_gauge" | "add_bridge" | "replace_gauge" | "remove_device";

export interface ProjectChange {
    kind: ProjectChangeKind;
    name: string;
    revision_before: number;
    revision_after: number;
    headline: string;
    /** What must now be provisioned, by display name; the Hub is named even before its record exists. */
    needing_provisioning: string[];
}

export const needing_provisioning = (project: ProjectSummary): string[] => {
    const names = project.devices.filter((device) => device.needs_provisioning).map(display_name);
    if (!project.devices.some((device) => device.role === "hub")) {
        names.push("Hub (not provisioned yet)");
    }
    return names;
};

export const describe_project_change = (
    kind: ProjectChangeKind,
    name: string,
    before: ProjectSummary,
    after: ProjectSummary
): ProjectChange => {
    const from = before.project_revision;
    const to = after.project_revision;
    const moved = to === from ? `Revision stays ${String(to)}` : `Revision ${String(from)} → ${String(to)}`;
    const removed = before.devices.find((device) => device.name === name);
    const headlines: Record<ProjectChangeKind, string> = {
        add_gauge: `Added Gauge ${name}. ${moved}: the Hub's roster gains an entry.`,
        add_bridge: `Added Bridge ${name}. ${moved}: a Bridge is not in the Hub's roster, so nothing another device holds changes.`,
        replace_gauge: `Replaced Gauge ${name} with a new unit: a new ID, pair root and address. ${moved}. ` +
            "The broadcast key was rotated, so every device needs provisioning.",
        remove_device: `Removed ${removed === undefined ? name : display_name(removed)}. ${moved}. ` +
            "The broadcast key was rotated, so every remaining device needs provisioning."
    };
    return {
        kind,
        name,
        revision_before: from,
        revision_after: to,
        headline: headlines[kind],
        needing_provisioning: needing_provisioning(after)
    };
};
