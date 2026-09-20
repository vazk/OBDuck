"""Decoding: hand-computed expectations, and the failures that must be loud.

Every expectation here is worked out by hand from the placeholder profile, not
copied from the implementation's own output. A vector generated and checked by
one implementation only proves it is self-consistent.
"""

import os
import tempfile
import unittest

import support

from obduck_schema import candump, dbc, obd, replay


class DbcIntelTests(unittest.TestCase):
    def setUp(self):
        self.profile = replay.load_profile(support.PROFILE)
        self.message = self.profile.dbc.message_named("ENGINE_DATA")

    def test_decodes_a_hand_built_frame(self):
        # EngineSpeed is bits 0..15, Intel, scale 0.25. 3250 rpm is raw 13000 =
        # 0x32C8, little-endian on the wire as C8 32.
        # ThrottlePosition is bits 16..23, scale 0.5. 42 % is raw 84 = 0x54.
        data = bytes.fromhex("c8325400000000")  # deliberately one byte short
        with self.assertRaises(dbc.DbcError):
            self.message.decode(data)

        data = bytes.fromhex("c832540000000000")
        decoded = self.message.decode(data)
        self.assertAlmostEqual(decoded["EngineSpeed"], 3250.0)
        self.assertAlmostEqual(decoded["ThrottlePosition"], 42.0)

    def test_encode_decode_round_trip(self):
        data = self.message.encode({"EngineSpeed": 6250.0, "ThrottlePosition": 100.0})
        decoded = self.message.decode(data)
        self.assertAlmostEqual(decoded["EngineSpeed"], 6250.0)
        self.assertAlmostEqual(decoded["ThrottlePosition"], 100.0)

    def test_value_that_does_not_fit_is_rejected(self):
        with self.assertRaises(dbc.DbcError):
            self.message.encode({"EngineSpeed": 1e9})


class DbcMotorolaTests(unittest.TestCase):
    def setUp(self):
        self.profile = replay.load_profile(support.PROFILE)
        self.message = self.profile.dbc.message_named("VEHICLE_DATA")

    def test_decodes_big_endian_start_bit(self):
        # VehicleSpeed starts at bit 7 (the MSB of byte 0), 16 bits, Motorola,
        # scale 0.0625. 88 kph is raw 1408 = 0x0580, big-endian as 05 80.
        data = bytes.fromhex("0580000000000000")
        self.assertAlmostEqual(self.message.decode(data)["VehicleSpeed"], 88.0)

    def test_byte_order_actually_differs_from_intel(self):
        data = bytes.fromhex("8005000000000000")
        self.assertNotAlmostEqual(self.message.decode(data)["VehicleSpeed"], 88.0)


class DbcSubsetTests(unittest.TestCase):
    def test_multiplexed_signal_is_refused_not_guessed(self):
        text = (
            "BO_ 500 MUX_FRAME: 8 ECU\n"
            ' SG_ Selector M : 0|8@1+ (1,0) [0|255] "" HUB\n'
            ' SG_ Value m0 : 8|8@1+ (1,0) [0|255] "" HUB\n'
        )
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "mux.dbc")
            support.write(path, text)
            with self.assertRaises(dbc.DbcError) as caught:
                dbc.load(path)
        self.assertIn("multiplex", str(caught.exception))

    def test_can_fd_length_is_refused(self):
        text = "BO_ 501 BIG_FRAME: 64 ECU\n"
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "fd.dbc")
            support.write(path, text)
            with self.assertRaises(dbc.DbcError) as caught:
                dbc.load(path)
        self.assertIn("CAN FD", str(caught.exception))


class ObdTests(unittest.TestCase):
    def setUp(self):
        self.diagnostics = replay.load_profile(support.PROFILE).diagnostics

    def test_coolant_temperature(self):
        # 03 41 05 66: three body bytes, mode 01 response, PID 05, A = 0x66 = 102.
        # 102 - 40 = 62 degC.
        frame = bytes.fromhex("0341056655555555")
        mode, pid, value = obd.decode_response(self.diagnostics, frame)
        self.assertEqual((mode, pid), (0x01, 0x05))
        self.assertAlmostEqual(value, 62.0)

    def test_rpm_is_two_bytes_over_four(self):
        # 04 41 0C 32 C8: ((0x32 * 256) + 0xC8) / 4 = 13000 / 4 = 3250 rpm.
        frame = bytes.fromhex("04410c32c8555555")
        _mode, _pid, value = obd.decode_response(self.diagnostics, frame)
        self.assertAlmostEqual(value, 3250.0)

    def test_exact_rational_scaling(self):
        # Throttle is A * 100 / 255, not A * 0.392. Raw 255 must be exactly 100.
        frame = bytes.fromhex("034111ff55555555")
        _mode, _pid, value = obd.decode_response(self.diagnostics, frame)
        self.assertEqual(value, 100.0)

    def test_mil_bit(self):
        on = obd.decode_response(self.diagnostics, bytes.fromhex("0641018107e50055"))
        off = obd.decode_response(self.diagnostics, bytes.fromhex("0641010007e50055"))
        self.assertAlmostEqual(on[2], 1.0)
        self.assertAlmostEqual(off[2], 0.0)

    def test_negative_response_yields_no_value(self):
        self.assertIsNone(
            obd.decode_response(self.diagnostics, bytes.fromhex("037f0112555555"))
        )

    def test_undeclared_pid_yields_no_value(self):
        self.assertIsNone(
            obd.decode_response(self.diagnostics, bytes.fromhex("0341fe0055555555"))
        )

    def test_multi_frame_is_refused(self):
        with self.assertRaises(obd.ObdError) as caught:
            obd.decode_response(self.diagnostics, bytes.fromhex("100a410001020304"))
        self.assertIn("ISO-TP", str(caught.exception))

    def test_declared_length_past_the_end_is_refused(self):
        with self.assertRaises(obd.ObdError):
            obd.decode_response(self.diagnostics, bytes.fromhex("07410c1a"))


class CandumpTests(unittest.TestCase):
    def test_parses_and_round_trips_a_line(self):
        line = "(1700000000.012345) can0 140#D00C010000000000"
        frame = candump.parse_line(line)
        self.assertEqual(frame.frame_id, 0x140)
        self.assertEqual(frame.t_us, 1700000000 * 1000000 + 12345)
        self.assertEqual(frame.data.hex().upper(), "D00C010000000000")
        self.assertEqual(frame.format_line(), line)

    def test_remote_frames_are_skipped(self):
        self.assertIsNone(candump.parse_line("(1700000000.000000) can0 140#R"))

    def test_rejects_a_can_fd_length(self):
        with self.assertRaises(candump.CaptureError):
            candump.parse_line("(1700000000.000000) can0 140#" + "00" * 12)

    def test_extended_identifier(self):
        frame = candump.parse_line("(1700000000.000000) can0 18DAF110#0102030405060708")
        self.assertTrue(frame.extended)
        self.assertEqual(frame.frame_id, 0x18DAF110)


if __name__ == "__main__":
    unittest.main()
