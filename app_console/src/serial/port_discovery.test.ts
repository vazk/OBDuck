import { describe, expect, it } from "vitest";
import {
    build_device_key,
    group_ports_by_device,
    normalize_port,
    parse_usb_interface_number,
    resolve_open_path,
    select_probe_candidates
} from "./port_discovery";
import type { RawPortInfo } from "./port_discovery";

/**
 * How macOS reports one ESP32-S3 Hub exposing two CDC interfaces — the Console product
 * interface and SLCAN. Two paths, both dial-in nodes, with no interface number anywhere,
 * because `@serialport/bindings-cpp` reads `kIODialinDeviceKey` and macOS supplies no
 * `pnpId`. This is the case step 6 must not resolve by port order.
 */
const MACOS_HUB_PORTS: RawPortInfo[] = [
    {
        path: "/dev/tty.usbmodem1101",
        manufacturer: "Espressif",
        serialNumber: "F412FA123456",
        locationId: "01100000",
        vendorId: "303a",
        productId: "1001"
    },
    {
        path: "/dev/tty.usbmodem1103",
        manufacturer: "Espressif",
        serialNumber: "F412FA123456",
        locationId: "01100000",
        vendorId: "303a",
        productId: "1001"
    }
];

const normalize_macos = (raw: RawPortInfo) => normalize_port(raw, "darwin");

describe("parse_usb_interface_number", () => {
    it("reads the Linux -ifNN suffix", () => {
        expect(parse_usb_interface_number("usb-Espressif_USB_device_F412FA123456-if02")).toBe(2);
    });

    it("reads the Windows MI_NN field", () => {
        expect(parse_usb_interface_number("USB\\VID_303A&PID_1001&MI_02\\6&1a2b3c&0&0002")).toBe(2);
    });

    it("returns null when there is no pnpId, which is every macOS port", () => {
        expect(parse_usb_interface_number(null)).toBeNull();
    });

    it("returns null for a pnpId that encodes no interface", () => {
        expect(parse_usb_interface_number("usb-FTDI_FT232R_A50285BI")).toBeNull();
    });
});

describe("resolve_open_path", () => {
    it("maps the macOS dial-in node to its callout twin, which is never enumerated", () => {
        expect(resolve_open_path("/dev/tty.usbmodem1101", "darwin")).toBe("/dev/cu.usbmodem1101");
    });

    it("leaves a macOS path alone when it is already a callout node", () => {
        expect(resolve_open_path("/dev/cu.usbmodem1101", "darwin")).toBe("/dev/cu.usbmodem1101");
    });

    it("never rewrites a Linux path, whose tty prefix has no trailing dot", () => {
        expect(resolve_open_path("/dev/ttyACM0", "linux")).toBe("/dev/ttyACM0");
        expect(resolve_open_path("/dev/ttyACM0", "darwin")).toBe("/dev/ttyACM0");
    });

    it("leaves a Windows path alone", () => {
        expect(resolve_open_path("COM7", "win32")).toBe("COM7");
    });
});

describe("normalize_port", () => {
    it("lowercases and strips the 0x prefix Windows puts on USB ids", () => {
        const port = normalize_port({ path: "COM7", vendorId: "0x303A", productId: "0x1001" }, "win32");

        expect(port.vendor_id).toBe("303a");
        expect(port.product_id).toBe("1001");
    });

    it("turns absent and blank fields into null rather than empty strings", () => {
        const port = normalize_port({ path: "/dev/ttyS0", manufacturer: "  ", serialNumber: undefined }, "linux");

        expect(port.manufacturer).toBeNull();
        expect(port.serial_number).toBeNull();
        expect(port.vendor_id).toBeNull();
    });

    it("rejects a non-hexadecimal USB id instead of passing it through", () => {
        expect(normalize_port({ path: "COM7", vendorId: "not-hex" }, "win32").vendor_id).toBeNull();
    });

    it("keeps the reported path and adds the path to open beside it", () => {
        const port = normalize_macos(MACOS_HUB_PORTS[0] as RawPortInfo);

        expect(port.path).toBe("/dev/tty.usbmodem1101");
        expect(port.open_path).toBe("/dev/cu.usbmodem1101");
    });
});

describe("build_device_key", () => {
    it("prefers the USB serial number and marks the key stable", () => {
        const result = build_device_key(normalize_macos(MACOS_HUB_PORTS[0] as RawPortInfo));

        expect(result.key).toBe("usb:303a:1001:F412FA123456");
        expect(result.is_stable).toBe(true);
    });

    it("falls back to bus location and marks the key unstable", () => {
        const result = build_device_key(
            normalize_port(
                { path: "/dev/tty.usbserial-10", locationId: "01100000", vendorId: "10c4", productId: "ea60" },
                "darwin"
            )
        );

        expect(result.key).toBe("loc:10c4:ea60:01100000");
        expect(result.is_stable).toBe(false);
    });

    it("never folds two unidentifiable ports into one device", () => {
        const first = build_device_key(normalize_port({ path: "/dev/ttyS0" }, "linux"));
        const second = build_device_key(normalize_port({ path: "/dev/ttyS1" }, "linux"));

        expect(first.key).not.toBe(second.key);
        expect(first.is_stable).toBe(false);
    });
});

describe("group_ports_by_device", () => {
    it("collapses one macOS device's two interfaces into a single group", () => {
        const groups = group_ports_by_device(MACOS_HUB_PORTS.map(normalize_macos));

        expect(groups).toHaveLength(1);
        expect(groups[0]?.ports).toHaveLength(2);
        expect(groups[0]?.has_stable_key).toBe(true);
        expect(groups[0]?.serial_number).toBe("F412FA123456");
    });

    it("keeps two identical units apart when their serial numbers differ", () => {
        const second_unit = MACOS_HUB_PORTS.map((port) => ({
            ...port,
            path: port.path.replace("110", "120"),
            serialNumber: "F412FA654321"
        }));

        const groups = group_ports_by_device([...MACOS_HUB_PORTS, ...second_unit].map(normalize_macos));

        expect(groups).toHaveLength(2);
        expect(groups.map((group) => group.serial_number)).toStrictEqual(["F412FA123456", "F412FA654321"]);
    });

    it("produces the same result whatever order the OS enumerated in", () => {
        const forward = group_ports_by_device(MACOS_HUB_PORTS.map(normalize_macos));
        const reversed = group_ports_by_device([...MACOS_HUB_PORTS].reverse().map(normalize_macos));

        expect(reversed).toStrictEqual(forward);
    });

    it("keeps a device without a serial number separate from one with the same vid and pid", () => {
        const anonymous = { path: "/dev/tty.usbmodem2101", locationId: "02100000", vendorId: "303a", productId: "1001" };
        const groups = group_ports_by_device([...MACOS_HUB_PORTS, anonymous].map(normalize_macos));

        expect(groups).toHaveLength(2);
        expect(groups.filter((group) => !group.has_stable_key)).toHaveLength(1);
    });
});

describe("select_probe_candidates", () => {
    it("offers both macOS interfaces, each as the path that can actually be opened", () => {
        const group = group_ports_by_device(MACOS_HUB_PORTS.map(normalize_macos))[0];
        const candidates = select_probe_candidates(group as NonNullable<typeof group>);

        expect(candidates.map((port) => port.open_path)).toStrictEqual([
            "/dev/cu.usbmodem1101",
            "/dev/cu.usbmodem1103"
        ]);
    });

    it("orders by USB interface number where the OS supplies one", () => {
        const linux_ports = [
            { path: "/dev/ttyACM1", pnpId: "usb-Espressif_dev-if02", serialNumber: "S1", vendorId: "303a" },
            { path: "/dev/ttyACM0", pnpId: "usb-Espressif_dev-if00", serialNumber: "S1", vendorId: "303a" }
        ];

        const group = group_ports_by_device(linux_ports.map((raw) => normalize_port(raw, "linux")))[0];
        const candidates = select_probe_candidates(group as NonNullable<typeof group>);

        expect(candidates.map((port) => port.usb_interface_number)).toStrictEqual([0, 2]);
    });
});
