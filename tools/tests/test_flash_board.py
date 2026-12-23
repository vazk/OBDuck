"""tools/flash_board.py picks the right board and the right port.

The part worth testing without a board is the choosing: which board a build is for, which
ports are a Hub's, and which bootloader port belongs to the Hub that was just asked to reboot.
Getting that wrong flashes one board's image onto the other.
"""

import os
import tempfile
import unittest
from unittest import mock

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

    def test_a_protocol_bench_build_is_for_whichever_board_its_mac_names(self):
        self.assertEqual(flash_board.board_for_build("build/protocol_bench_a"), "bench")
        self.assertEqual(flash_board.board_for_build("build/protocol_bench_b/"), "bench")

    def test_a_bridge_build_is_for_the_board_its_mac_names(self):
        self.assertEqual(flash_board.board_for_build("build/fw_bridge"), "bridge")
        self.assertEqual(flash_board.board_for_build("build/fw_bridge_log/"), "bridge")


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


BENCH_ON_GAUGE = Port("/dev/cu.usbmodem2101", 0x303A, 0x1001, "28:84:85:B0:8A:E4")
HUB_BOOTLOADER = Port("/dev/cu.usbmodem2201", 0x303A, 0x1001, "44:BD:8D:7C:2E:04")


class MacTests(unittest.TestCase):
    def test_a_mac_is_accepted_with_or_without_colons_in_either_case(self):
        self.assertEqual(flash_board.normal_mac("44:bd:8d:7c:2e:04"), "44BD8D7C2E04")
        self.assertEqual(flash_board.normal_mac("44BD8D7C2E04"), "44BD8D7C2E04")
        self.assertEqual(flash_board.normal_mac("44-bd-8d-7c-2e-04"), "44BD8D7C2E04")

    def test_anything_that_is_not_six_bytes_of_hex_is_refused(self):
        for text in ("", "44:bd:8d:7c:2e", "44:bd:8d:7c:2e:04:00", "zz:bd:8d:7c:2e:04", None):
            self.assertIsNone(flash_board.normal_mac(text))


class PlanTests(unittest.TestCase):
    """How a board is put into its bootloader depends on what it is running now, and that
    is read from its ports, not from the build being flashed."""

    def test_a_board_on_its_built_in_port_is_reset_through_it(self):
        # fw_gauge, or the bench itself, on either board.
        plan = flash_board.plan_for_mac("28:84:85:b0:8a:e4", [HUB_SLCAN, HUB_SECOND, BENCH_ON_GAUGE])
        self.assertEqual(plan, ("reset", BENCH_ON_GAUGE.device))

    def test_a_board_running_fw_hub_is_asked_to_reboot_through_its_tinyusb_ports(self):
        plan = flash_board.plan_for_mac("44:bd:8d:7c:2e:04", [GAUGE, HUB_SLCAN, HUB_SECOND])
        self.assertEqual(plan, ("touch", [HUB_SLCAN.device, HUB_SECOND.device]))

    def test_a_board_already_in_its_bootloader_is_flashed_without_a_reset(self):
        # The ROM's port and an application's built-in port look alike; both take a reset
        # into download mode, which the ROM ignores.
        plan = flash_board.plan_for_mac("44BD8D7C2E04", [GAUGE, HUB_BOOTLOADER])
        self.assertEqual(plan, ("reset", HUB_BOOTLOADER.device))

    def test_an_absent_board_has_no_plan(self):
        self.assertIsNone(flash_board.plan_for_mac("02:00:00:00:00:01", [GAUGE, HUB_SLCAN, OTHER]))

    def test_another_vendors_port_with_the_same_serial_is_never_chosen(self):
        imposter = Port("/dev/cu.usbserial-9", 0x10C4, 0xEA60, "28:84:85:B0:8A:E4")
        self.assertIsNone(flash_board.plan_for_mac("28:84:85:b0:8a:e4", [imposter]))


class BenchFlashTests(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.TemporaryDirectory()
        self.build = os.path.join(self.root.name, "protocol_bench_a")
        os.makedirs(self.build)
        with open(os.path.join(self.build, "flash_args"), "w", encoding="utf-8") as handle:
            handle.write("0x0 bootloader/bootloader.bin\n")

    def tearDown(self):
        self.root.cleanup()

    def test_a_bench_build_needs_a_mac(self):
        with mock.patch.object(flash_board, "list_ports") as list_ports, \
                mock.patch("sys.stderr"):
            self.assertEqual(flash_board.main([self.build]), 2)
            list_ports.assert_not_called()

    def test_a_malformed_mac_is_refused_before_any_port_is_touched(self):
        with mock.patch.object(flash_board, "list_ports") as list_ports, \
                mock.patch("sys.stderr"):
            self.assertEqual(flash_board.main([self.build, "--mac", "44:bd"]), 2)
            list_ports.assert_not_called()

    def test_a_bench_build_onto_a_board_running_fw_hub_goes_through_its_bootloader(self):
        listings = [[GAUGE, HUB_SLCAN, HUB_SECOND], [GAUGE], [GAUGE, HUB_BOOTLOADER]]
        with mock.patch.object(flash_board, "list_ports", side_effect=listings), \
                mock.patch.object(flash_board, "touch") as touch, \
                mock.patch.object(flash_board, "esptool", return_value=0) as esptool, \
                mock.patch.object(flash_board.time, "sleep"), \
                mock.patch("sys.stdout"):
            self.assertEqual(flash_board.main([self.build, "--mac", "44:bd:8d:7c:2e:04"]), 0)
        self.assertEqual(sorted(call.args[0] for call in touch.call_args_list),
                         [HUB_SLCAN.device, HUB_SECOND.device])
        esptool.assert_called_once_with(self.build, HUB_BOOTLOADER.device, "no_reset")

    def test_a_bench_build_onto_a_board_on_its_built_in_port_is_reset_through_it(self):
        with mock.patch.object(flash_board, "list_ports", return_value=[HUB_SLCAN, BENCH_ON_GAUGE]), \
                mock.patch.object(flash_board, "touch") as touch, \
                mock.patch.object(flash_board, "esptool", return_value=0) as esptool, \
                mock.patch("sys.stdout"):
            self.assertEqual(flash_board.main([self.build, "--mac", "28:84:85:b0:8a:e4"]), 0)
        touch.assert_not_called()
        esptool.assert_called_once_with(self.build, BENCH_ON_GAUGE.device, "default_reset")

    def test_an_absent_board_is_reported_with_the_boards_that_are_present(self):
        with mock.patch.object(flash_board, "list_ports", return_value=[GAUGE, HUB_SLCAN]), \
                mock.patch.object(flash_board, "esptool") as esptool, \
                mock.patch("sys.stderr") as stderr:
            self.assertEqual(flash_board.main([self.build, "--mac", "02:00:00:00:00:01"]), 2)
        esptool.assert_not_called()
        written = "".join(call.args[0] for call in stderr.write.call_args_list)
        self.assertIn("28:84:85:B0:8A:E4", written)
        self.assertIn("44BD8D7C2E04", written)


class BridgeFlashTests(unittest.TestCase):
    """fw_bridge goes onto the same Nano board as the Hub, and it is reached through its
    built-in port like the Gauge. With a Gauge and a Hub on the same laptop, only a MAC says
    which board is meant (D-069, D-070)."""

    def setUp(self):
        self.root = tempfile.TemporaryDirectory()
        self.build = os.path.join(self.root.name, "fw_bridge")
        os.makedirs(self.build)
        with open(os.path.join(self.build, "flash_args"), "w", encoding="utf-8") as handle:
            handle.write("0x0 bootloader/bootloader.bin\n")

    def tearDown(self):
        self.root.cleanup()

    def test_a_bridge_build_needs_a_mac(self):
        with mock.patch.object(flash_board, "list_ports") as list_ports, \
                mock.patch("sys.stderr"):
            self.assertEqual(flash_board.main([self.build]), 2)
            list_ports.assert_not_called()

    def test_a_bridge_build_onto_the_board_running_the_bench_is_reset_through_its_built_in_port(self):
        bench_b = Port("/dev/cu.usbmodem3101", 0x303A, 0x1001, "24:58:7C:DE:01:02")
        with mock.patch.object(flash_board, "list_ports", return_value=[GAUGE, HUB_SLCAN, HUB_SECOND, bench_b]), \
                mock.patch.object(flash_board, "touch") as touch, \
                mock.patch.object(flash_board, "esptool", return_value=0) as esptool, \
                mock.patch("sys.stdout"):
            self.assertEqual(flash_board.main([self.build, "--mac", "24:58:7c:de:01:02"]), 0)
        touch.assert_not_called()
        esptool.assert_called_once_with(self.build, bench_b.device, "default_reset")

    def test_a_bridge_build_onto_a_board_running_fw_hub_goes_through_its_bootloader(self):
        listings = [[GAUGE, HUB_SLCAN, HUB_SECOND], [GAUGE], [GAUGE, HUB_BOOTLOADER]]
        with mock.patch.object(flash_board, "list_ports", side_effect=listings), \
                mock.patch.object(flash_board, "touch"), \
                mock.patch.object(flash_board, "esptool", return_value=0) as esptool, \
                mock.patch.object(flash_board.time, "sleep"), \
                mock.patch("sys.stdout"):
            self.assertEqual(flash_board.main([self.build, "--mac", "44:bd:8d:7c:2e:04"]), 0)
        esptool.assert_called_once_with(self.build, HUB_BOOTLOADER.device, "no_reset")

    def test_a_bridge_build_by_port_alone_is_flashed_through_it(self):
        # A board put into its bootloader by hand.
        with mock.patch.object(flash_board, "list_ports") as list_ports, \
                mock.patch.object(flash_board, "esptool", return_value=0) as esptool:
            self.assertEqual(flash_board.main([self.build, "--port", "/dev/cu.usbmodem9"]), 0)
            list_ports.assert_not_called()
        esptool.assert_called_once_with(self.build, "/dev/cu.usbmodem9", "no_reset")


if __name__ == "__main__":
    unittest.main()
