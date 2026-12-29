// What a discovered device is, in words: how it was identified, whether its protocol is one this
// Console speaks and why not, how it relates to the open project, and what to warn about.
//
// The renderer names a device only by its `device_handle`, which lasts until the next
// discovery. A device with no USB serial number (`has_stable_key: false`) cannot be recognised
// after a replug, and that is said, not hidden.

import type { DeviceRoleName, DiscoveredDevice } from "../ipc/console_ipc";

export type Tone = "good" | "warn" | "bad" | "neutral";

export interface DeviceViewModel {
    device_handle: string;
    /** "Hub", "Gauge", "Bridge", or what is known without Hello. */
    title: string;
    identification: { label: string; explanation: string; tone: Tone };
    compatibility: { label: string; explanation: string; refused: boolean } | null;
    relation: { label: string; tone: Tone };
    /** Things the operator must see: no stable key, busy, a pending transaction. */
    warnings: string[];
    /** Term and value pairs, for display. */
    facts: [string, string][];
}

export const ROLE_TITLES: Readonly<Record<DeviceRoleName, string>> = {
    hub: "Hub",
    gauge: "Gauge",
    bridge: "Bridge"
};

export const NO_STABLE_KEY_WARNING =
    "No USB serial number: this device cannot be recognised after a replug, and two identical units look the same until probed.";

/** MVP firmware has no factory-reset gesture: a unit another project or record holds is recovered this way. */
const RECOVER_BY_ERASING = "recover it by erasing its provisioning partitions (prov_a, prov_b, prov_stage) with esptool, never all of flash: NVS holds the radio epoch";

const short_hex = (hex: string): string => (hex.length > 12 ? `${hex.slice(0, 8)}…${hex.slice(-4)}` : hex);

const version_text = (major: number | null, minor: number | null): string =>
    major === null ? "unknown" : `${String(major)}.${minor === null ? "?" : String(minor)}`;

const identification_of = (device: DiscoveredDevice): DeviceViewModel["identification"] => {
    const port = device.usb.port_path ?? "an interface";
    switch (device.identification) {
        case "product":
            return { label: "Identified", explanation: `Answered Hello on ${port}.`, tone: "good" };
        case "incompatible":
            return {
                label: "Incompatible",
                explanation: `Answered on ${port} under another product-protocol major. This Console refuses it.`,
                tone: "bad"
            };
        case "slcan_only":
            return {
                label: "SLCAN only",
                explanation: "Only the Hub's SLCAN interface answered; its Console interface did not. It cannot be provisioned or viewed until it does.",
                tone: "warn"
            };
        case "silent":
            return {
                label: "Silent",
                explanation: "No interface answered. Check it is powered and running OBDuck firmware, then scan again.",
                tone: "warn"
            };
        case "not_probed":
            if (device.busy) {
                return { label: "In use", explanation: "Another operation holds this device, so it was not probed again.", tone: "neutral" };
            }
            return device.usb.vendor_id === null
                ? {
                    label: "Not USB",
                    explanation: "No USB vendor ID: a serial port that is not a USB device, such as a Bluetooth one. It is never probed.",
                    tone: "neutral"
                }
                : {
                    label: "Not probed",
                    explanation: "Not an Espressif USB vendor ID, so no bytes were sent to it. Tick \"Probe other vendors\" to probe it.",
                    tone: "neutral"
                };
    }
};

const compatibility_of = (device: DiscoveredDevice): DeviceViewModel["compatibility"] => {
    const compatibility = device.compatibility;
    if (compatibility === null) {
        return null;
    }
    const console_version = version_text(compatibility.console_major, compatibility.console_minor);
    const device_version = version_text(compatibility.device_major, compatibility.device_minor);
    if (compatibility.compatible) {
        return {
            label: `Protocol ${device_version}`,
            explanation: `Compatible: the device speaks ${device_version}, this Console ${console_version}.`,
            refused: false
        };
    }
    const newer = compatibility.device_major !== null && compatibility.device_major > compatibility.console_major;
    const device_major = compatibility.device_major === null ? "unknown" : String(compatibility.device_major);
    return {
        label: `Protocol ${device_version}: refused`,
        explanation:
            `Refused: the device speaks product-protocol major ${device_major}, ` +
            `this Console speaks ${console_version}. ` +
            (newer ? "Update the Console." : "Update the device firmware.") +
            " A different major is never provisioned or viewed.",
        refused: true
    };
};

const relation_of = (device: DiscoveredDevice): DeviceViewModel["relation"] => {
    const project_id = device.hello?.project_id_hex ?? "";
    switch (device.relation) {
        case "factory":
            return device.hello === null
                ? { label: "Unknown: not identified", tone: "neutral" }
                : { label: "Factory-fresh: no identity yet", tone: "neutral" };
        case "this_project":
            return device.record_name === null
                ? { label: `From this project, but its record is gone: ${RECOVER_BY_ERASING}`, tone: "bad" }
                : { label: `In this project as ${device.record_name}`, tone: "good" };
        case "other_project":
            return {
                label: project_id === ""
                    ? "Not usable with this project"
                    : `Belongs to another project (${short_hex(project_id)}); ${RECOVER_BY_ERASING}`,
                tone: "bad"
            };
        case "faulted":
            // D-087: never healthy. It runs nothing until it is provisioned again.
            return {
                label: `Configuration fault: provision again${device.record_name === null ? "" : ` (${device.record_name})`}`,
                tone: "warn"
            };
        case "no_project":
            return { label: "Open a project to see how it relates", tone: "neutral" };
    }
};

const title_of = (device: DiscoveredDevice): string => {
    const hello = device.hello;
    if (hello === null) {
        if (device.identification === "slcan_only") {
            return "Hub (SLCAN interface)";
        }
        return device.usb.vendor_id === null ? "Serial port, not USB" : "Unidentified USB device";
    }
    return hello.role === null ? `Unknown device kind ${String(hello.device_kind)}` : ROLE_TITLES[hello.role];
};

/** A serial port with no USB vendor ID that nothing identified: not a USB device (a Bluetooth
 * serial port, a UART). The window folds these into one line of paths instead of a card each. */
export const is_other_serial_port = (device: DiscoveredDevice): boolean =>
    device.usb.vendor_id === null && device.hello === null && device.identification === "not_probed" && !device.busy;

export interface DiscoveredList {
    /** USB devices, and anything that answered: a card each. */
    cards: DiscoveredDevice[];
    /** Every path of the other serial ports, sorted, for the collapsed "Other serial ports" line. */
    other_ports: string[];
}

export const split_discovered = (devices: readonly DiscoveredDevice[]): DiscoveredList => {
    const cards: DiscoveredDevice[] = [];
    const other_ports: string[] = [];
    for (const device of devices) {
        if (is_other_serial_port(device)) {
            other_ports.push(...(device.usb.port_paths.length === 0 ? [device.usb.device_key] : device.usb.port_paths));
        } else {
            cards.push(device);
        }
    }
    return { cards, other_ports: other_ports.sort((left, right) => left.localeCompare(right)) };
};

export const describe_device = (device: DiscoveredDevice): DeviceViewModel => {
    const warnings: string[] = [];
    // A port that is not USB has no USB serial number to miss.
    if (!device.usb.has_stable_key && device.usb.vendor_id !== null) {
        warnings.push(NO_STABLE_KEY_WARNING);
    }
    if (device.busy) {
        warnings.push("Busy: another operation holds this device.");
    }
    const hello = device.hello;
    if (hello !== null && hello.pending_transaction_id_hex !== "") {
        warnings.push(`Holds an unfinished provisioning transaction ${short_hex(hello.pending_transaction_id_hex)}.`);
    }

    const usb = device.usb;
    const facts: [string, string][] = usb.vendor_id === null
        ? [["Ports", usb.port_paths.join(", ") || "none listed"]]
        : [["USB", `${usb.vendor_id}:${usb.product_id ?? "----"}`], ["Serial", usb.serial_number ?? "none"]];
    if (usb.port_path !== null) {
        facts.push(["Port", usb.port_path]);
    }
    if (hello !== null) {
        facts.push(
            ["Kind", `${hello.role === null ? "unknown" : ROLE_TITLES[hello.role]} (${String(hello.device_kind)})`],
            ["Hardware", hello.hardware || "unknown"],
            ["Firmware", hello.firmware || "unknown"],
            ["State", hello.provisioning_state]
        );
        if (hello.device_id_hex !== "") {
            facts.push(["Device ID", short_hex(hello.device_id_hex)], ["Revision", String(hello.project_revision)]);
        }
        facts.push(["Factory MAC", hello.factory_mac_hex]);
    }

    return {
        device_handle: device.device_handle,
        title: title_of(device),
        identification: identification_of(device),
        compatibility: compatibility_of(device),
        relation: relation_of(device),
        warnings,
        facts
    };
};

/** What a collapsed attached-device row shows: its kind's icon, name, role, state and port. */
export interface DeviceRowSummary {
    /** The kind, for its icon, or null for what did not say (a silent or unidentified device). */
    role: DeviceRoleName | null;
    /** The project record's name when it has one, else what it is: "Gauge", "Serial port, not USB". */
    name: string;
    /** "Hub", "Gauge", "Bridge", or "Unknown". */
    role_label: string;
    state: { label: string; tone: Tone };
    /** The port it was found on, or its handle. */
    port: string;
}

const row_state = (device: DiscoveredDevice, model: DeviceViewModel): DeviceRowSummary["state"] => {
    if (device.busy) {
        return { label: "In use", tone: "neutral" };
    }
    if (device.identification !== "product") {
        return { label: model.identification.label, tone: model.identification.tone };
    }
    if (model.compatibility?.refused === true) {
        return { label: "Refused", tone: "bad" };
    }
    switch (device.relation) {
        case "this_project":
            return device.record_name === null ? { label: "Record gone", tone: "bad" } : { label: "This project", tone: "good" };
        case "other_project":
            return { label: "Another project", tone: "bad" };
        case "faulted":
            return { label: "Configuration fault", tone: "warn" };
        case "factory":
            return { label: "Factory-fresh", tone: "neutral" };
        case "no_project":
            return { label: "Identified", tone: "good" };
    }
};

/** A device's collapsed row: a few words; the details are its expanded card (`describe_device`). */
export const device_row_summary = (device: DiscoveredDevice): DeviceRowSummary => {
    const role = device.hello?.role ?? null;
    const model = describe_device(device);
    return {
        role,
        name: device.record_name ?? model.title,
        role_label: role === null ? "Unknown" : ROLE_TITLES[role],
        state: row_state(device, model),
        port: device.usb.port_path ?? device.usb.port_paths[0] ?? device.device_handle
    };
};

/** Discovery split for the Project & provisioning tab: the rows always shown, and what waits
 * behind "Show all serial ports". */
export interface AttachedSplit {
    /** OBDuck units, Espressif devices that did not answer, and busy ones: a row each. */
    rows: DiscoveredDevice[];
    /** Other vendors' USB devices, never probed unless asked: a row each, behind the toggle. */
    hidden_rows: DiscoveredDevice[];
    /** Every path of the serial ports that are not USB devices, sorted, behind the toggle. */
    hidden_ports: string[];
}

/** Another vendor's USB device that was not probed: not an OBDuck unit until it answers Hello. */
const is_unprobed_usb = (device: DiscoveredDevice): boolean =>
    device.usb.vendor_id !== null && device.hello === null && device.identification === "not_probed" && !device.busy;

export const split_attached = (devices: readonly DiscoveredDevice[]): AttachedSplit => {
    const { cards, other_ports } = split_discovered(devices);
    return {
        rows: cards.filter((device) => !is_unprobed_usb(device)),
        hidden_rows: cards.filter(is_unprobed_usb),
        hidden_ports: other_ports
    };
};
