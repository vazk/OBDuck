// The device badges in the window's status bar: one item per device record of the open project
// (the Hub, each Gauge, each Bridge), each with a status dot and how it is attached, so the
// operator sees on every tab which units are attached and whether they are in step with the
// project. Only OBDuck units appear: other serial ports never do.
//
// The dot's colour, in words beside it for the tooltip and the screen reader:
//
//   good     attached (the last scan found a unit whose Hello carries the record's device ID) and
//            in step: provisioned at the record's revision, no fault.
//   warn     attached, but it needs provisioning (behind the record's revision, holding a pending
//            transaction, factory) or carries another note the cards already show.
//   bad      attached but faulted (a configuration or storage fault, or Hello's FAULTED state), or
//            a unit claiming the record's ID with the wrong kind or hardware.
//   neutral  not attached, or not scanned yet.
//
// With no project open it shows the units the last scan identified, by kind, without names.
//
// It decides nothing of its own about provisioning: a record's status is the wizard's
// (`build_wizard`), a unit's identification and relation are the device card's (`describe_device`),
// and a Hub's faults and revision are its status report's, read from the Hub panel's state. No
// DOM, no IPC.

import type { DeviceRoleName, DiscoveredDevice, HubStatus, ProjectSummary } from "../ipc/console_ipc";
import { describe_device, ROLE_TITLES } from "./device_view";
import type { Tone } from "./device_view";
import { build_wizard, CONFIGURATION_FAULT, display_name } from "./provision_wizard";
import type { WizardStep } from "./provision_wizard";

export interface StripItem {
    /** The record's key (`record_key`), or `unit:<handle>` for a unit with no project open. */
    key: string;
    role: DeviceRoleName;
    /** What the item shows beside its icon: the record's name, or the unit's kind. */
    label: string;
    /** The item's name with its kind, for a screen reader: "Gauge left-pillar", "Hub". */
    accessible_name: string;
    tone: Tone;
    /** The state in a few words: "Attached and in step". */
    state: string;
    /** Why, in words: every reason the state has, then where the unit is attached. */
    detail: string;
    /** How it is attached: over USB (the last scan found it), or null when it is not. "radio" is
     * a unit heard through another; MVP finds units by USB only, so it does not occur yet. */
    link: "usb" | "radio" | null;
    /** The attached unit's handle, whose row a click opens, or null when none is attached. */
    device_handle: string | null;
    /** What a click locates on the Project & provisioning tab when no unit is attached. */
    target: { kind: "record"; key: string } | { kind: "unit"; device_handle: string };
}

export interface DeviceStrip {
    /** "Devices of STI", or "Attached units" with no project open. */
    title: string;
    items: StripItem[];
    /** Shown when there is no item, or null. */
    empty_text: string | null;
}

export interface StripContext {
    project: ProjectSummary | null;
    discovery: { generation: number; devices: readonly DiscoveredDevice[] };
    /** The Hub panel's last status and the handle it is about. */
    hub: { device_handle: string | null; status: HubStatus | null };
}

const STATE_WORDS: Readonly<Record<Tone, string>> = {
    good: "Attached and in step",
    warn: "Attached, needs attention",
    bad: "Attached, faulted",
    neutral: "Not attached"
};

const kind_of = (hello: NonNullable<DiscoveredDevice["hello"]>): string =>
    hello.role === null ? `a unit of unknown kind ${String(hello.device_kind)}` : `a ${ROLE_TITLES[hello.role]}`;

const where = (unit: DiscoveredDevice): string => `On ${unit.usb.port_path ?? unit.device_handle}.`;

const state_reasons = (
    step: WizardStep,
    expected_hardware: string | null,
    provisioned_revision: number | null,
    unit: DiscoveredDevice,
    hub_status: HubStatus | null
): { tone: Tone; state: string; reasons: string[] } => {
    const hello = unit.hello;
    if (hello === null) {
        return { tone: "neutral", state: STATE_WORDS.neutral, reasons: [] };
    }
    // Another kind, or other hardware, answering with this record's ID is never this record's unit.
    if (hello.role !== step.role) {
        return {
            tone: "bad",
            state: "Wrong unit",
            reasons: [`${kind_of(hello)} answers with this record's device ID.`]
        };
    }
    if (expected_hardware !== null && hello.hardware !== expected_hardware) {
        return {
            tone: "bad",
            state: "Wrong unit",
            reasons: [`It reports hardware ${hello.hardware || "unknown"}; the record says ${expected_hardware}.`]
        };
    }

    const card = describe_device(unit);
    const bad: string[] = [];
    if (unit.relation === "faulted" || hello.provisioning_state === "faulted") {
        bad.push(`${CONFIGURATION_FAULT}.`);
    }
    if (hub_status !== null) {
        if (hub_status.configuration_fault && bad.length === 0) {
            bad.push("Its status reports a configuration fault.");
        }
        if (hub_status.storage_fault) {
            bad.push("Its status reports a storage fault.");
        }
    }
    if (card.identification.tone === "bad") {
        bad.push(card.identification.explanation);
    }
    if (card.relation.tone === "bad") {
        bad.push(`${card.relation.label}.`);
    }
    if (bad.length > 0) {
        return { tone: "bad", state: STATE_WORDS.bad, reasons: bad };
    }

    const warn: string[] = [];
    if (step.status !== "provisioned") {
        warn.push(`${step.status_label}.`);
    }
    if (hello.provisioning_state === "factory") {
        warn.push("Factory-fresh: it holds no identity yet.");
    } else if (hello.provisioning_state === "unknown") {
        warn.push("Its provisioning state is unknown.");
    }
    if (hello.pending_transaction_id_hex !== "" || hello.provisioning_state === "pending-transaction") {
        warn.push("It holds an unfinished provisioning transaction.");
    }
    if (provisioned_revision !== null && hello.project_revision !== provisioned_revision) {
        warn.push(`It holds revision ${String(hello.project_revision)}; the project provisioned it at ${String(provisioned_revision)}.`);
    }
    if (hub_status !== null && hub_status.project_revision !== hub_status.console_project_revision) {
        warn.push(`Its status says it holds revision ${String(hub_status.project_revision)}; the project is at ${String(hub_status.console_project_revision)}.`);
    }
    if (card.relation.tone === "warn") {
        warn.push(`${card.relation.label}.`);
    }
    if (warn.length > 0) {
        return { tone: "warn", state: STATE_WORDS.warn, reasons: Array.from(new Set(warn)) };
    }
    return { tone: "good", state: STATE_WORDS.good, reasons: [`${step.status_label}, the project's.`] };
};

const record_item = (project: ProjectSummary, step: WizardStep, context: StripContext): StripItem => {
    const record = project.devices.find((candidate) =>
        candidate.role === step.role && (step.role === "hub" || candidate.name === step.record_name));
    const device_id_hex = step.role === "hub" ? project.hub_device_id_hex : record?.device_id_hex ?? "";
    const label = step.role === "hub" ? ROLE_TITLES.hub : step.record_name;
    const accessible_name = record === undefined ? ROLE_TITLES.hub : display_name(record);
    const base = { key: step.key, role: step.role, label, accessible_name, target: { kind: "record" as const, key: step.key } };

    const units = device_id_hex === ""
        ? []
        : context.discovery.devices.filter((device) => device.hello !== null && device.hello.device_id_hex === device_id_hex);
    if (units.length === 0) {
        const why = context.discovery.generation === 0
            ? "Scan to find it."
            : `The last scan found no unit answering with its ID. ${step.status_label}.`;
        return {
            ...base,
            tone: "neutral",
            state: context.discovery.generation === 0 ? "Not scanned yet" : STATE_WORDS.neutral,
            detail: why,
            link: null,
            device_handle: null
        };
    }
    // A unit that is not this record's own, answering with its ID, is what the operator must see.
    const wrong = units.find((unit) => unit.hello?.role !== step.role ||
        (record?.hardware !== null && record?.hardware !== undefined && unit.hello?.hardware !== record.hardware));
    const unit = wrong ?? units[0]!;
    const hub_status = step.role === "hub" && context.hub.device_handle === unit.device_handle ? context.hub.status : null;
    const judged = state_reasons(step, record?.hardware ?? null, record?.provisioned_revision ?? null, unit, hub_status);
    return {
        ...base,
        tone: judged.tone,
        state: judged.state,
        detail: [...judged.reasons, where(unit)].join(" "),
        link: "usb",
        device_handle: unit.device_handle
    };
};

export const device_strip = (context: StripContext): DeviceStrip => {
    const project = context.project;
    if (project === null) {
        const items = context.discovery.devices.flatMap((unit): StripItem[] => {
            const role = unit.hello?.role ?? null;
            if (unit.identification !== "product" || role === null) {
                return [];
            }
            const card = describe_device(unit);
            return [{
                key: `unit:${unit.device_handle}`,
                role,
                label: ROLE_TITLES[role],
                accessible_name: ROLE_TITLES[role],
                tone: "good",
                state: card.identification.label,
                detail: `${card.identification.explanation} Open a project to see how it relates.`,
                link: "usb",
                device_handle: unit.device_handle,
                target: { kind: "unit", device_handle: unit.device_handle }
            }];
        });
        return {
            title: "Attached units",
            items,
            empty_text: items.length > 0 ? null : context.discovery.generation === 0 ? "Not scanned" : "No OBDuck unit found"
        };
    }
    const steps = build_wizard(project, context.discovery.devices).steps;
    const hub = steps.filter((step) => step.role === "hub");
    const gauges = steps.filter((step) => step.role === "gauge");
    const bridges = steps.filter((step) => step.role === "bridge");
    return {
        title: `Devices of ${project.name}`,
        items: [...hub, ...gauges, ...bridges].map((step) => record_item(project, step, context)),
        empty_text: null
    };
};
