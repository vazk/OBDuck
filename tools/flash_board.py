#!/usr/bin/env python3
"""Flash an OBDuck board over its USB-C port, without the BOOT and RESET buttons.

    . ~/esp/esp-idf-v5.5.5/export.sh && python tools/flash_board.py build/fw_hub

The build directory says which board is meant: a directory named for fw_hub flashes the Hub,
one named for fw_gauge flashes the Gauge, and nothing else is touched.

The two boards reach their bootloader differently:

- The Gauge leaves the S3's built-in USB-Serial-JTAG port in place (D-070), so esptool resets it
  into download mode through that port.
- The Hub's TinyUSB has taken that port, so this script opens the Hub's second interface at
  1200 baud, the firmware reboots into its ROM bootloader (D-072), and the bootloader's own
  USB-Serial-JTAG port appears. That port is matched to the Hub by serial number, the chip's
  MAC, which the Hub's own ports carry too. A port's name is no use for this: plugged into the
  same socket, two boards' bootloaders get the same name.

Either way the reset after writing is the watchdog: on these boards the RTS reset brings the
chip back up in the bootloader. Run it with ESP-IDF's Python, which has esptool and pyserial.
"""

import argparse
import os
import subprocess
import sys
import time

ESPRESSIF_VID = 0x303A
USB_SERIAL_JTAG_PID = 0x1001
OBDUCK_TINYUSB_PID = 0x4001
TOUCH_BAUD = 1200
BOOTLOADER_WAIT_S = 10.0
POLL_S = 0.25


def board_for_build(build_dir):
    """'hub' or 'gauge', from the build directory's name, or None."""
    name = os.path.basename(os.path.normpath(build_dir))
    if name.startswith("fw_hub"):
        return "hub"
    if name.startswith("fw_gauge"):
        return "gauge"
    return None


def jtag_ports(ports):
    return sorted(p.device for p in ports
                  if p.vid == ESPRESSIF_VID and p.pid == USB_SERIAL_JTAG_PID)


def hub_ports(ports):
    """The Hub's TinyUSB ports, grouped by serial number so two Hubs are not merged."""
    hubs = {}
    for port in ports:
        if port.vid == ESPRESSIF_VID and port.pid == OBDUCK_TINYUSB_PID:
            hubs.setdefault(port.serial_number or "", []).append(port.device)
    return {serial: sorted(devices) for serial, devices in hubs.items()}


def same_chip(serial_a, serial_b):
    """Whether two USB serial numbers name one chip. The Hub's TinyUSB serial is its MAC as
    `44BD8D7C2E04`; the ROM's USB-Serial-JTAG writes the same MAC as `44:BD:8D:7C:2E:04`."""
    def normal(serial):
        return (serial or "").replace(":", "").upper()
    return normal(serial_a) != "" and normal(serial_a) == normal(serial_b)


def bootloader_port_for(serial, ports):
    """The USB-Serial-JTAG port of the chip with this serial number, or None."""
    matches = [p.device for p in ports
               if p.vid == ESPRESSIF_VID and p.pid == USB_SERIAL_JTAG_PID
               and same_chip(p.serial_number, serial)]
    return matches[0] if len(matches) == 1 else None


def list_ports():
    from serial.tools import list_ports as serial_list_ports
    return list(serial_list_ports.comports())


def touch(device):
    """Opens a port at 1200 baud and closes it. The Hub reboots into its bootloader on it."""
    import serial
    try:
        port = serial.Serial(device, TOUCH_BAUD)
        port.close()
    except (OSError, serial.SerialException):
        # The Hub may already be going: its USB disappears as it restarts.
        pass


def esptool(build_dir, port, before):
    command = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "-p", port, "-b", "460800",
               "--before", before, "--after", "watchdog_reset", "write_flash", "@flash_args"]
    print(f"flashing {build_dir} through {port}", flush=True)
    return subprocess.call(command, cwd=build_dir)


def flash_gauge(build_dir, explicit_port):
    port = explicit_port
    if port is None:
        candidates = jtag_ports(list_ports())
        if len(candidates) != 1:
            print(f"expected one USB-Serial-JTAG port for the Gauge, found {candidates}; "
                  "name it with --port", file=sys.stderr)
            return 2
        port = candidates[0]
    return esptool(build_dir, port, "default_reset")


def flash_hub(build_dir, explicit_port):
    if explicit_port is not None:
        # The board was put into its bootloader by hand, for a Hub image without D-072.
        return esptool(build_dir, explicit_port, "no_reset")

    ports = list_ports()
    hubs = hub_ports(ports)
    if len(hubs) != 1:
        print(f"expected one Hub on USB, found {len(hubs)}. For a Hub whose image predates "
              "D-072, hold BOOT, tap RESET, release BOOT, and pass the bootloader's port with "
              "--port", file=sys.stderr)
        return 2
    (serial, devices), = hubs.items()
    print(f"asking the Hub {serial} to reboot into its bootloader", flush=True)
    for device in devices:
        touch(device)

    deadline = time.time() + BOOTLOADER_WAIT_S
    while time.time() < deadline:
        port = bootloader_port_for(serial, list_ports())
        if port is not None:
            # Already in the bootloader: a reset first would start the application again.
            return esptool(build_dir, port, "no_reset")
        time.sleep(POLL_S)
    print("the Hub's bootloader port did not appear. Its image may predate D-072: hold BOOT, "
          "tap RESET, release BOOT, and pass the port with --port", file=sys.stderr)
    return 3


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("build_dir", help="build/fw_hub, build/fw_gauge, or a variant of either")
    parser.add_argument("--port", help="the port to flash through, when it cannot be found alone")
    args = parser.parse_args(argv)

    board = board_for_build(args.build_dir)
    if board is None:
        print(f"{args.build_dir} is not named for fw_hub or fw_gauge", file=sys.stderr)
        return 2
    if not os.path.isfile(os.path.join(args.build_dir, "flash_args")):
        print(f"{args.build_dir} has no flash_args: build it first", file=sys.stderr)
        return 2
    if board == "hub":
        return flash_hub(args.build_dir, args.port)
    return flash_gauge(args.build_dir, args.port)


if __name__ == "__main__":
    sys.exit(main())
