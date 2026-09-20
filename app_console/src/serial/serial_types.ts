// Types for the serial-discovery adapter.
//
// These describe *what the operating system says is attached*. They carry no OBDuck
// protocol meaning: deciding that a port is a Hub or a Gauge requires a `Hello` exchange
// over the Console product interface (`docs/17-mvp-usb-protocol.md`), which is implemented
// in `src/protocol/` and is not part of this module.

/** A single OS serial port, normalized away from `node-serialport`'s camelCase shape. */
export interface SerialPortDescriptor {
    /**
     * The device path exactly as enumeration reported it.
     *
     * On macOS this is always the dial-in node, e.g. `/dev/tty.usbmodem1101`, because
     * `@serialport/bindings-cpp` reads `kIODialinDeviceKey` from the IO registry. Report it
     * unchanged; use `open_path` to open anything.
     */
    path: string;
    /**
     * The path the Console should actually open.
     *
     * Equal to `path` on Linux and Windows. On macOS it is the `/dev/cu.*` callout twin of
     * the reported dial-in node: the kernel publishes both for every serial device, and the
     * dial-in node applies modem-control semantics that a USB CDC session does not want.
     */
    open_path: string;
    /** USB vendor id as lowercase hex without a prefix, e.g. `303a`. Null for non-USB ports. */
    vendor_id: string | null;
    /** USB product id as lowercase hex without a prefix, e.g. `1001`. Null for non-USB ports. */
    product_id: string | null;
    /** USB iSerial string. This is what makes a device identifiable across a replug. */
    serial_number: string | null;
    manufacturer: string | null;
    /** OS bus location. Stable while the device stays in the same port, not across replug. */
    location_id: string | null;
    /** Raw OS device identity string. Linux/Windows only; always null on macOS. */
    pnp_id: string | null;
    /**
     * USB interface number parsed out of `pnp_id` when the OS encodes one.
     *
     * A Hub exposes two CDC interfaces (Console product and SLCAN), so the interface number
     * is the only OS-level way to tell them apart without opening the port. macOS does not
     * expose it, so on the primary host OS this is always null and the Console must probe.
     */
    usb_interface_number: number | null;
}

/**
 * The set of serial ports that belong to one physical USB device.
 *
 * Grouping exists so the Console never has to pick "the first port" or "the port after the
 * one that worked last time". It probes the interfaces of an identified device instead.
 */
export interface UsbDeviceGroup {
    /** Stable-if-possible identity for the device. See `has_stable_key`. */
    device_key: string;
    vendor_id: string | null;
    product_id: string | null;
    serial_number: string | null;
    location_id: string | null;
    manufacturer: string | null;
    /**
     * False when the device reports no USB serial number, so the group had to be keyed on
     * bus location. Such a device cannot be recognised after a replug into another port, and
     * two identical units are indistinguishable until probed. Surface this; do not hide it.
     */
    has_stable_key: boolean;
    /** Every interface of this device, in stable sorted order. */
    ports: SerialPortDescriptor[];
}
