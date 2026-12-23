"""The bench CAN monitor's LAWICEL and status-line parsing (tools/can_monitor/monitor.py).

The monitor counts "valid frames", so what it accepts as a frame is the number the person at
the car reads. These tests hold it to the Hub's own line format (lib_firmware slcan): exact
lengths, hex only, DLC 0 to 8, IDs inside their format, and an optional 4-digit timestamp.
"""

import unittest

import support  # noqa: F401  (puts tools/ on sys.path)

from can_monitor import monitor


class FrameLineTests(unittest.TestCase):
    def test_a_standard_frame_parses(self):
        frame = monitor.parse_frame_line(b"t7E8804410C1AF8000000")
        self.assertEqual(frame["id"], 0x7E8)
        self.assertFalse(frame["extended"])
        self.assertFalse(frame["remote"])
        self.assertEqual(frame["dlc"], 8)
        self.assertEqual(frame["data"], bytes([0x04, 0x41, 0x0C, 0x1A, 0xF8, 0, 0, 0]))
        self.assertIsNone(frame["timestamp"])

    def test_an_extended_frame_and_remote_frames_parse(self):
        frame = monitor.parse_frame_line(b"T18DAF11017F")
        self.assertEqual(frame["id"], 0x18DAF110)
        self.assertTrue(frame["extended"])
        self.assertEqual(frame["data"], b"\x7f")

        remote = monitor.parse_frame_line(b"r0014")
        self.assertTrue(remote["remote"])
        self.assertEqual(remote["dlc"], 4)
        self.assertEqual(remote["data"], b"")

        extended_remote = monitor.parse_frame_line(b"R1FFFFFFF0")
        self.assertTrue(extended_remote["extended"])
        self.assertTrue(extended_remote["remote"])

    def test_a_trailing_timestamp_is_accepted_and_read(self):
        frame = monitor.parse_frame_line(b"t1230EA5F")
        self.assertEqual(frame["dlc"], 0)
        self.assertEqual(frame["timestamp"], 0xEA5F)

    def test_malformed_lines_are_not_frames(self):
        for line in [
            b"",
            b"t12",
            b"t8000",  # standard ID above 0x7FF
            b"T200000000",  # extended ID above 29 bits
            b"t1239" + b"00" * 9,  # DLC 9
            b"t12320A",  # fewer data digits than the DLC
            b"t12320A0B0C",  # extra digits that are not a 4-digit timestamp
            b"t12G0",
            b"t1231ZZ",
            b"r123100",  # data on a remote frame
            b"V0101",
            b"F00",
            b"z",
        ]:
            with self.subTest(line=line):
                self.assertIsNone(monitor.parse_frame_line(line))


class LineSplitterTests(unittest.TestCase):
    def test_bell_is_its_own_event_and_lines_end_at_cr(self):
        splitter = monitor.LineSplitter()
        events = splitter.feed(b"t1230\r\x07V0101\rt12")
        self.assertEqual(events, [("line", b"t1230"), ("bell", b""), ("line", b"V0101")])
        self.assertEqual(splitter.feed(b"30\r"), [("line", b"t1230")])

    def test_an_overlong_line_is_reported_once_as_garbage(self):
        splitter = monitor.LineSplitter()
        events = splitter.feed(b"x" * 200 + b"\rt1230\r")
        self.assertEqual(events, [("garbage", b""), ("line", b"t1230")])


class StatusLineTests(unittest.TestCase):
    def test_the_hub_status_line_parses(self):
        line = (
            "I (30453) hub: can mode LISTEN_ONLY, tx gate disabled, channel open listen-only, "
            "rx 1234, dropped 0, refused tx 2, errors passive, slcan host connected, "
            "last reset power-on"
        )
        status = monitor.parse_status_line(line)
        self.assertEqual(status["mode"], "LISTEN_ONLY")
        self.assertEqual(status["tx_gate"], "disabled")
        self.assertEqual(status["channel"], "open listen-only")
        self.assertEqual(status["rx"], 1234)
        self.assertEqual(status["refused_tx"], 2)
        self.assertEqual(status["errors"], "passive")
        self.assertEqual(status["slcan_host"], "connected")
        self.assertEqual(status["last_reset"], "power-on")

    def test_the_first_board_builds_status_line_still_parses(self):
        # Before `last reset` was added, and with the old "errors passive none" wording.
        line = (
            "I (40451) hub: can mode LISTEN_ONLY, tx gate disabled, channel closed, rx 0, "
            "dropped 0, refused tx 0, errors none, slcan host absent"
        )
        status = monitor.parse_status_line(line)
        self.assertEqual(status["channel"], "closed")
        self.assertEqual(status["errors"], "none")
        self.assertIsNone(status["last_reset"])

    def test_other_log_lines_are_not_status(self):
        self.assertIsNone(monitor.parse_status_line("I (28073) can_twai: started at 500000 bit/s"))


class StateTests(unittest.TestCase):
    def test_changed_bytes_are_tracked_per_id_but_not_on_first_sight(self):
        state = monitor.MonitorState(500000)
        first = monitor.parse_frame_line(b"t0D1201AA")
        second = monitor.parse_frame_line(b"t0D1202AA")
        state.record_frame(first, 100.0)
        entry = state.ids["SD1"]
        self.assertEqual(entry["changed_at"][:2], [0.0, 0.0])
        state.record_frame(second, 100.5)
        self.assertEqual(entry["changed_at"][0], 100.5)
        self.assertEqual(entry["changed_at"][1], 0.0)
        self.assertEqual(state.valid_frames, 2)

    def test_standard_and_extended_ids_with_the_same_number_are_different_keys(self):
        state = monitor.MonitorState(500000)
        state.record_frame(monitor.parse_frame_line(b"t1230"), 1.0)
        state.record_frame(monitor.parse_frame_line(b"T000001230"), 1.0)
        self.assertEqual(sorted(state.ids), ["S123", "X123"])

    def test_status_flags_are_named(self):
        self.assertEqual(monitor.describe_status_flags(0x00), [])
        self.assertEqual(monitor.describe_status_flags(0x2C), ["error warning", "data overrun", "error passive"])
        self.assertEqual(monitor.describe_status_flags(0x80), ["bus error"])


class ArgumentTests(unittest.TestCase):
    def test_the_page_opens_in_a_browser_unless_told_not_to(self):
        self.assertTrue(monitor.parse_args([]).browser)
        self.assertFalse(monitor.parse_args(["--no-browser"]).browser)

    def test_the_page_url_names_the_loopback_address_and_the_chosen_port(self):
        self.assertEqual(monitor.page_url(8765), "http://127.0.0.1:8765/")
        self.assertEqual(monitor.page_url(9000), "http://127.0.0.1:9000/")


if __name__ == "__main__":
    unittest.main()
