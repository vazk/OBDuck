#!/usr/bin/env python3
"""Flash an OBDuck board over its USB-C port, without the BOOT and RESET buttons.

    . ~/esp/esp-idf-v5.5.5/export.sh && python tools/flash_board.py build/fw_hub
    . ~/esp/esp-idf-v5.5.5/export.sh && python tools/flash_board.py build/fw_bridge --mac 24:58:7c:de:01:02
    . ~/esp/esp-idf-v5.5.5/export.sh && python tools/flash_board.py build/protocol_bench_a --mac 44:bd:8d:7c:2e:04

The build directory says which board is meant: a directory named for fw_hub flashes the Hub,
one named for fw_gauge flashes the Gauge, and nothing else is touched.

A protocol bench build (build/protocol_bench_a or build/protocol_bench_b) can go onto either
board, so it names the board by MAC with --mac, and is refused without one. So does a fw_bridge
build: the receive-only Bridge (D-069) is the same Nano board as the Hub, so only its MAC says
which one is meant. The board may be running fw_hub, fw_gauge, fw_bridge or the bench; what it
is running now, read from its ports, decides how it reaches its bootloader, not the build being
flashed. --mac works for the hub and gauge builds too, when more than one board is plugged in.

The two boards reach their bootloader differently:

- The Gauge and the Bridge leave the S3's built-in USB-Serial-JTAG port in place (D-070), so
  esptool resets them into download mode through that port.
- The Hub's TinyUSB has taken that port, so this script opens the Hub's second interface at
  1200 baud, the firmware reboots into its ROM bootloader (D-072), and the bootloader's own
  USB-Serial-JTAG port appears. That port is matched to the Hub by serial number, the chip's
  MAC, which the Hub's own ports carry too. A port's name is no use for this: plugged into the
  same socket, two boards' bootloaders get the same name.

Either way the reset after writing is the watchdog: on these boards the RTS reset brings the
chip back up in the bootloader. The watchdog restarts the chip while esptool still holds its
port, so esptool can exit with an error as the board leaves the bus. Once every image has
verified, that error is reported as the reset it is, and the flash as a success; an error any
earlier is a failure. Run it with ESP-IDF's Python, which has esptool and pyserial.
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

# What esptool 4 and 5 print as write_flash ends: once per image after its hash matched the
# file, once when every image is written, and once as the watchdog reset begins.
VERIFIED_LINE = "Hash of data verified."
LEAVING_LINE = "Leaving..."
WATCHDOG_LINE = "Hard resetting with a watchdog..."


def board_for_build(build_dir):
    """'hub', 'gauge', 'bridge' or 'bench', from the build directory's name, or None."""
    name = os.path.basename(os.path.normpath(build_dir))
    if name.startswith("fw_hub"):
        return "hub"
    if name.startswith("fw_gauge"):
        return "gauge"
    if name.startswith("fw_bridge"):
        return "bridge"
    if name.startswith("protocol_bench"):
        return "bench"
    return None


# Builds that can go onto more than one board, so the board is named by MAC.
BOARD_BY_MAC = ("bench", "bridge")


def normal_mac(text):
    """A MAC as 12 uppercase hex digits, from any of 44:bd:8d:7c:2e:04, 44-BD-..., or
    44BD8D7C2E04; None for anything that is not six bytes of hex."""
    if not text:
        return None
    digits = text.replace(":", "").replace("-", "").upper()
    if len(digits) != 12 or any(ch not in "0123456789ABCDEF" for ch in digits):
        return None
    return digits


def plan_for_mac(mac, ports):
    """How to reach the bootloader of the board with this MAC, from its ports now:

        ("reset", port)     its built-in USB-Serial-JTAG port is present - fw_gauge, the
                            bench, or the ROM bootloader itself - and esptool resets it into
                            download mode through that port
        ("touch", ports)    it is running fw_hub, whose TinyUSB ports reboot it into the ROM
                            bootloader on a 1200-baud open (D-072)
        None                no Espressif port carries that MAC
    """
    wanted = normal_mac(mac)
    if wanted is None:
        return None
    jtag = [p.device for p in ports
            if p.vid == ESPRESSIF_VID and p.pid == USB_SERIAL_JTAG_PID
            and same_chip(p.serial_number, wanted)]
    if len(jtag) == 1:
        return ("reset", jtag[0])
    tinyusb = sorted(p.device for p in ports
                     if p.vid == ESPRESSIF_VID and p.pid == OBDUCK_TINYUSB_PID
                     and same_chip(p.serial_number, wanted))
    if tinyusb:
        return ("touch", tinyusb)
    return None


def describe_boards(ports):
    """The Espressif boards on USB, by serial number, for an error message."""
    serials = sorted({p.serial_number or "?" for p in ports
                      if p.vid == ESPRESSIF_VID and p.pid in (USB_SERIAL_JTAG_PID, OBDUCK_TINYUSB_PID)})
    return ", ".join(serials) if serials else "none"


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


def image_count(build_dir):
    """How many images the build's flash_args writes: each is an offset, such as 0x10000,
    then a file; the options before them hold no offset."""
    with open(os.path.join(build_dir, "flash_args"), encoding="utf-8") as handle:
        return sum(1 for token in handle.read().split() if token.lower().startswith("0x"))


def reset_after_verifying(output, images):
    """Whether esptool got as far as its watchdog reset, after writing every image and
    checking each one's hash against its file.

    The watchdog restarts the chip while esptool still holds its port, so the port can vanish
    under it and esptool exits with an error: seen as "Device error" on the bench. That error
    says nothing about the flash, which was verified before the reset began. An error before
    that line is a real failure, whatever its wording, and so is a run in which fewer hashes
    were verified than flash_args has images."""
    lines = [line.strip() for line in output]
    if WATCHDOG_LINE not in lines:
        return False
    before_reset = lines[:lines.index(WATCHDOG_LINE)]
    return (images > 0 and before_reset.count(VERIFIED_LINE) == images
            and LEAVING_LINE in before_reset)


def esptool(build_dir, port, before):
    command = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "-p", port, "-b", "460800",
               "--before", before, "--after", "watchdog_reset", "write_flash", "@flash_args"]
    print(f"flashing {build_dir} through {port}", flush=True)
    # esptool's output is passed through as it comes and kept, so the verdict below can be
    # read from it. Unbuffered, or its progress would arrive in blocks.
    output = []
    with subprocess.Popen(command, cwd=build_dir, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, text=True, errors="replace",
                          env=dict(os.environ, PYTHONUNBUFFERED="1")) as process:
        for line in process.stdout:
            sys.stdout.write(line)
            sys.stdout.flush()
            output.append(line)
        status = process.wait()
    if status == 0:
        return 0
    if reset_after_verifying(output, image_count(build_dir)):
        print("every image verified; esptool's error came from the watchdog reset: "
              "board reset; it left the bus as expected", flush=True)
        return 0
    print(f"flashing failed: esptool exited with {status} before every image was written and "
          "verified", file=sys.stderr)
    return status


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


def wait_for_bootloader(serial):
    deadline = time.time() + BOOTLOADER_WAIT_S
    while time.time() < deadline:
        port = bootloader_port_for(serial, list_ports())
        if port is not None:
            return port
        time.sleep(POLL_S)
    return None


def flash_by_mac(build_dir, mac):
    ports = list_ports()
    plan = plan_for_mac(mac, ports)
    if plan is None:
        print(f"no board with MAC {mac} on USB; boards present: {describe_boards(ports)}",
              file=sys.stderr)
        return 2
    action, target = plan
    if action == "reset":
        return esptool(build_dir, target, "default_reset")

    print(f"asking the board {normal_mac(mac)} to reboot into its bootloader", flush=True)
    for device in target:
        touch(device)
    port = wait_for_bootloader(normal_mac(mac))
    if port is None:
        print("the board's bootloader port did not appear. Its image may predate D-072: hold "
              "BOOT, tap RESET, release BOOT, and pass the port with --port", file=sys.stderr)
        return 3
    # Already in the bootloader: a reset first would start the application again.
    return esptool(build_dir, port, "no_reset")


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

    port = wait_for_bootloader(serial)
    if port is not None:
        # Already in the bootloader: a reset first would start the application again.
        return esptool(build_dir, port, "no_reset")
    print("the Hub's bootloader port did not appear. Its image may predate D-072: hold BOOT, "
          "tap RESET, release BOOT, and pass the port with --port", file=sys.stderr)
    return 3


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("build_dir",
                        help="build/fw_hub, build/fw_gauge, build/fw_bridge, build/protocol_bench_a or _b, or a variant")
    parser.add_argument("--port", help="the port to flash through, when it cannot be found alone")
    parser.add_argument("--mac", help="the board to flash, by its MAC; required for a bench or bridge build")
    args = parser.parse_args(argv)

    board = board_for_build(args.build_dir)
    if board is None:
        print(f"{args.build_dir} is not named for fw_hub, fw_gauge, fw_bridge or protocol_bench",
              file=sys.stderr)
        return 2
    if args.mac is not None and normal_mac(args.mac) is None:
        print(f"{args.mac} is not a MAC: six bytes of hex, such as 44:bd:8d:7c:2e:04",
              file=sys.stderr)
        return 2
    if board in BOARD_BY_MAC and args.mac is None and args.port is None:
        what = "a protocol bench build" if board == "bench" else "a Bridge build"
        print(f"{what} can go onto either Nano board: name it with --mac",
              file=sys.stderr)
        return 2
    if not os.path.isfile(os.path.join(args.build_dir, "flash_args")):
        print(f"{args.build_dir} has no flash_args: build it first", file=sys.stderr)
        return 2
    if args.port is not None and board in BOARD_BY_MAC:
        # A board put into its bootloader by hand.
        return esptool(args.build_dir, args.port, "no_reset")
    if args.mac is not None and args.port is None:
        return flash_by_mac(args.build_dir, args.mac)
    if board == "hub":
        return flash_hub(args.build_dir, args.port)
    return flash_gauge(args.build_dir, args.port)


if __name__ == "__main__":
    sys.exit(main())
