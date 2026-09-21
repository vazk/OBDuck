// Serial discovery adapter.
//
// W0 foundation for step 6's exit criterion: "identifies a directly connected Hub or Gauge
// without guessing serial-port order". The guessing that criterion forbids is picking a port
// by its position in the enumeration. This module removes the need for that by (1) keeping
// every USB identity field the OS gives us and (2) grouping the ports of one physical device
// together, so a caller probes the interfaces of a known device rather than a global list.
//
// It deliberately stops short of deciding *what* a device is. `docs/17-mvp-usb-protocol.md`
// says the Console settles that with a `Hello` request on the product CDC interface. That
// lives in `src/protocol/`, which this module does not import and must not grow into.

import { SerialPort } from "serialport";
import type { SerialPortDescriptor, UsbDeviceGroup } from "./serial_types";

/** `pnpId` interface suffix on Linux, e.g. `usb-Espressif_USB_JTAG_serial_debug_unit-if00`. */
const LINUX_INTERFACE_PATTERN = /-if([0-9a-f]{2})\b/i;

/** `pnpId` interface field on Windows, e.g. `USB\VID_303A&PID_1001&MI_02\6&1a2b3c&0&0002`. */
const WINDOWS_INTERFACE_PATTERN = /&MI_([0-9a-f]{2})\b/i;

/** Prefix of the macOS dial-in device node. Its callout twin has the `/dev/cu.` prefix. */
const MACOS_DIALIN_PREFIX = "/dev/tty.";
const MACOS_CALLOUT_PREFIX = "/dev/cu.";

/** The raw record `node-serialport` returns, reduced to the fields this adapter reads. */
export interface RawPortInfo {
    path: string;
    manufacturer?: string | undefined;
    serialNumber?: string | undefined;
    pnpId?: string | undefined;
    locationId?: string | undefined;
    productId?: string | undefined;
    vendorId?: string | undefined;
}

const clean_string = (value: string | undefined | null): string | null => {
    if (typeof value !== "string") {
        return null;
    }

    const trimmed = value.trim();
    return trimmed.length > 0 ? trimmed : null;
};

const clean_hex_id = (value: string | undefined | null): string | null => {
    const trimmed = clean_string(value);
    if (trimmed === null) {
        return null;
    }

    // Windows reports `0x303A`, macOS reports `303a`, Linux reports `303a`. Normalize.
    const without_prefix = trimmed.replace(/^0x/i, "").toLowerCase();
    return /^[0-9a-f]+$/.test(without_prefix) ? without_prefix : null;
};

/**
 * Extract the USB interface number from an OS device identity string.
 *
 * Returns null on macOS, which supplies no `pnpId` at all. That is a real limitation, not an
 * oversight: on the primary MVP host OS the Hub's two CDC interfaces are distinguishable
 * only by probing them.
 */
export const parse_usb_interface_number = (pnp_id: string | null): number | null => {
    if (pnp_id === null) {
        return null;
    }

    const match = WINDOWS_INTERFACE_PATTERN.exec(pnp_id) ?? LINUX_INTERFACE_PATTERN.exec(pnp_id);
    if (match === null || match[1] === undefined) {
        return null;
    }

    return Number.parseInt(match[1], 16);
};

/**
 * Resolve the path to open from the path enumeration reported.
 *
 * `@serialport/bindings-cpp` reads `kIODialinDeviceKey` on macOS, so every macOS port comes
 * back as `/dev/tty.*` and the `/dev/cu.*` callout twin is never listed even though the
 * kernel publishes it for every serial device. Derive it rather than filtering dial-in paths
 * out, because filtering would discard every macOS port — including the Hub's.
 *
 * `platform` is a parameter so both branches are testable from either host.
 */
export const resolve_open_path = (path: string, platform: string = process.platform): string => {
    if (platform !== "darwin" || !path.startsWith(MACOS_DIALIN_PREFIX)) {
        return path;
    }

    return `${MACOS_CALLOUT_PREFIX}${path.slice(MACOS_DIALIN_PREFIX.length)}`;
};

/** Convert one `node-serialport` record into the adapter's own shape. */
export const normalize_port = (raw: RawPortInfo, platform: string = process.platform): SerialPortDescriptor => {
    const pnp_id = clean_string(raw.pnpId);

    return {
        path: raw.path,
        open_path: resolve_open_path(raw.path, platform),
        vendor_id: clean_hex_id(raw.vendorId),
        product_id: clean_hex_id(raw.productId),
        serial_number: clean_string(raw.serialNumber),
        manufacturer: clean_string(raw.manufacturer),
        location_id: clean_string(raw.locationId),
        pnp_id: pnp_id,
        usb_interface_number: parse_usb_interface_number(pnp_id)
    };
};

/**
 * Build the key that decides which ports belong to the same physical device.
 *
 * A USB serial number gives a key that survives a replug into a different port. Without one
 * the best available key is bus location, which does not. `has_stable_key` on the group says
 * which of the two happened.
 */
export const build_device_key = (port: SerialPortDescriptor): { key: string; is_stable: boolean } => {
    const vendor = port.vendor_id ?? "-";
    const product = port.product_id ?? "-";

    if (port.serial_number !== null) {
        return { key: `usb:${vendor}:${product}:${port.serial_number}`, is_stable: true };
    }

    if (port.location_id !== null) {
        return { key: `loc:${vendor}:${product}:${port.location_id}`, is_stable: false };
    }

    // Not a USB device, or an OS that told us nothing. One group per port is the only
    // defensible answer; never fold unidentifiable ports together.
    return { key: `path:${port.path}`, is_stable: false };
};

/**
 * Group ports by physical device. Pure, so it is unit-testable without hardware attached.
 *
 * Groups and the ports inside them are sorted by key and path so the result is stable across
 * calls. Enumeration order from the OS is never meaningful and is never relied on.
 */
export const group_ports_by_device = (ports: SerialPortDescriptor[]): UsbDeviceGroup[] => {
    const groups = new Map<string, UsbDeviceGroup>();

    for (const port of ports) {
        const { key, is_stable } = build_device_key(port);
        const existing = groups.get(key);

        if (existing === undefined) {
            groups.set(key, {
                device_key: key,
                vendor_id: port.vendor_id,
                product_id: port.product_id,
                serial_number: port.serial_number,
                location_id: port.location_id,
                manufacturer: port.manufacturer,
                has_stable_key: is_stable,
                ports: [port]
            });
        } else {
            existing.ports.push(port);
            existing.manufacturer = existing.manufacturer ?? port.manufacturer;
        }
    }

    const result = [...groups.values()];

    for (const group of result) {
        group.ports.sort((left, right) => left.path.localeCompare(right.path));
    }

    result.sort((left, right) => left.device_key.localeCompare(right.device_key));
    return result;
};

/**
 * The interfaces of one device, in the order the Console should probe them: the SLCAN
 * version query first on each, then `Hello` only where that query did not get an SLCAN
 * answer (`slcan_identification.ts`).
 *
 * Lowest known USB interface number first, then by path. An unknown interface number sorts
 * last because it carries no information. This is an ordering convention for a probe
 * sequence, not a claim about which interface is the Console product interface — a Hub
 * exposes two, and only `Hello` settles which is which.
 */
export const select_probe_candidates = (group: UsbDeviceGroup): SerialPortDescriptor[] => {
    return [...group.ports].sort((left, right) => {
        const left_interface = left.usb_interface_number ?? Number.MAX_SAFE_INTEGER;
        const right_interface = right.usb_interface_number ?? Number.MAX_SAFE_INTEGER;

        if (left_interface !== right_interface) {
            return left_interface - right_interface;
        }

        return left.path.localeCompare(right.path);
    });
};

/** Enumerate every serial port the OS currently reports. */
export const list_serial_ports = async (): Promise<SerialPortDescriptor[]> => {
    const raw_ports = await SerialPort.list();
    return raw_ports.map((raw) => normalize_port(raw as RawPortInfo, process.platform));
};

/** Enumerate serial ports and group them by the physical device they belong to. */
export const list_usb_devices = async (): Promise<UsbDeviceGroup[]> => {
    return group_ports_by_device(await list_serial_ports());
};
