"""tools/flash_board.py picks the right board and the right port.

The part worth testing without a board is the choosing: which board a build is for, which
ports are a Hub's, and which bootloader port belongs to the Hub that was just asked to reboot.
Getting that wrong flashes one board's image onto the other.
"""

import unittest

import support  # noqa: F401  (puts tools/ on sys.path)

import flash_board


class Port:
    def __init__(self, device, vid, pid, serial_number=None):
        self.device = device
        self.vid = vid
        self.pid = pid
        self.serial_number = serial_number


HUB_SLCAN = Port("/dev/cu.usbmodem44BD8D7C2E041", 0x303A, 0x4001, "44BD8D7C2E04")
HUB_SECOND = Port("/dev/cu.usbmodem44BD8D7C2E043", 0x303A, 0x4001, "44BD8D7C2E04")
GAUGE = Port("/dev/cu.usbmodem2101", 0x303A, 0x1001, "28:84:85:B0:8A:E4")
OTHER = Port("/dev/cu.usbserial-0001", 0x10C4, 0xEA60, "0001")


class BoardForBuildTests(unittest.TestCase):
    def test_the_build_directory_names_the_board(self):
        self.assertEqual(flash_board.board_for_build("build/fw_hub"), "hub")
        self.assertEqual(flash_board.board_for_build("build/fw_hub_log/"), "hub")
        self.assertEqual(flash_board.board_for_build("build/fw_gauge"), "gauge")
        self.assertEqual(flash_board.board_for_build("build/fw_gauge_log"), "gauge")

    def test_anything_else_is_refused(self):
        self.assertIsNone(flash_board.board_for_build("build/idf_compile_check"))
        self.assertIsNone(flash_board.board_for_build("build"))


class PortSelectionTests(unittest.TestCase):
    def test_only_the_built_in_port_counts_as_usb_serial_jtag(self):
        self.assertEqual(flash_board.jtag_ports([HUB_SLCAN, HUB_SECOND, GAUGE, OTHER]),
                         [GAUGE.device])

    def test_a_hubs_two_interfaces_are_one_hub(self):
        self.assertEqual(flash_board.hub_ports([HUB_SLCAN, GAUGE, HUB_SECOND]),
                         {"44BD8D7C2E04": [HUB_SLCAN.device, HUB_SECOND.device]})

    def test_two_hubs_stay_two(self):
        other_hub = Port("/dev/cu.usbmodemAAAA1", 0x303A, 0x4001, "AAAA")
        self.assertEqual(len(flash_board.hub_ports([HUB_SLCAN, HUB_SECOND, other_hub])), 2)

    def test_the_hubs_bootloader_is_found_by_its_mac(self):
        hub_bootloader = Port("/dev/cu.usbmodem2201", 0x303A, 0x1001, "44:BD:8D:7C:2E:04")
        ports = [GAUGE, hub_bootloader]
        self.assertEqual(flash_board.bootloader_port_for("44BD8D7C2E04", ports),
                         hub_bootloader.device)

    def test_a_gauge_is_never_taken_for_the_hubs_bootloader(self):
        # Seen on the bench: the Gauge unplugged and the Hub put in the same socket gave the
        # Hub's bootloader the name the Gauge's port had had. The serial number tells them apart.
        self.assertIsNone(flash_board.bootloader_port_for("44BD8D7C2E04", [GAUGE]))

    def test_an_empty_serial_matches_nothing(self):
        anonymous = Port("/dev/cu.usbmodem9", 0x303A, 0x1001, None)
        self.assertIsNone(flash_board.bootloader_port_for("", [anonymous]))


if __name__ == "__main__":
    unittest.main()
