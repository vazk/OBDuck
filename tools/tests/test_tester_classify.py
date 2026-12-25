"""Classifying a diagnostic tester from a capture (tools/obduck_schema/tester.py and
tools/classify_tester.py).

The fixtures are synthetic: byte shapes from the open implementations, invented values,
no recorded traffic, and the only "VIN" is seventeen ASCII digits of 1 that the tool must
still refuse to print.
"""

import json
import os
import tempfile
import unittest

import support

from obduck_schema import candump, tester


def frame(t_us, frame_id, data_hex):
    return candump.Frame(t_us, "slcan0", frame_id, False, bytes.fromhex(data_hex))


def broadcast(t0_us, count=20, period_us=20000):
    frames = []
    for index in range(count):
        t_us = t0_us + index * period_us
        frames.append(frame(t_us, 0x140, "D00C010000000000"))
        frames.append(frame(t_us + 1000, 0x360, "0000005500000000"))
    return frames


def segment(t0_us, frame_id, payload, fc_from=None):
    """One ISO-TP message as CAN frames: a single frame, or a first frame, the other
    side's flow control when `fc_from` is given, and consecutive frames 500 us apart."""
    if len(payload) <= 7:
        return [frame(t0_us, frame_id, "0{0:X}".format(len(payload)) + payload.hex().ljust(14, "0"))]
    frames = [frame(t0_us, frame_id, "1{0:03X}".format(len(payload)) + payload[:6].hex())]
    if fc_from is not None:
        frames.append(frame(t0_us + 500, fc_from, "3000000000000000"))
    offset = 6
    sequence = 1
    t_us = t0_us + 1000
    while offset < len(payload):
        chunk = payload[offset : offset + 7]
        frames.append(frame(t_us, frame_id, "2{0:X}".format(sequence) + chunk.hex().ljust(14, "0")))
        offset += 7
        sequence = (sequence + 1) & 0x0F
        t_us += 500
    return frames


def ssm_init_exchange(t0_us):
    """7E0 AA, answered by a 57-byte EA init carrying an invented ECU ID."""
    payload = bytes.fromhex("EA" + "A21011" + "8F12783007") + bytes([0xFF] * 48)
    assert len(payload) == 57
    return segment(t0_us, 0x7E0, bytes([0xAA])) + segment(t0_us + 3000, 0x7E8, payload, fc_from=0x7E0)


def ssm_read_exchange(t0_us, addresses, values):
    body = bytes([0xA8, 0x00]) + b"".join(address.to_bytes(3, "big") for address in addresses)
    reply = bytes([0xE8]) + bytes(values)
    return segment(t0_us, 0x7E0, body, fc_from=0x7E8) + segment(t0_us + 4000, 0x7E8, reply, fc_from=0x7E0)


def obd_exchange(t0_us, request_id, request_hex, response_hex):
    return segment(t0_us, request_id, bytes.fromhex(request_hex)) + segment(
        t0_us + 2000, 0x7E8, bytes.fromhex(response_hex), fc_from=0x7E0
    )


class ClassificationTests(unittest.TestCase):
    def test_ssm_requests_are_named_and_addresses_listed(self):
        result = tester.classify_request(bytes.fromhex("A80000000E00000F000008"))
        self.assertEqual((result.protocol, result.service), (tester.SSM, 0xA8))
        self.assertEqual(result.fields["addresses"], [0x00000E, 0x00000F, 0x000008])
        self.assertIn("00000E 00000F 000008", result.detail)
        self.assertFalse(result.write)

    def test_ssm_writes_are_flagged(self):
        result = tester.classify_request(bytes.fromhex("B800006040"))
        self.assertTrue(result.write)
        self.assertEqual(result.fields["address"], 0x000060)

    def test_the_init_response_yields_the_ecu_id(self):
        payload = bytes.fromhex("EAA210118F12783007") + bytes(32)
        result = tester.classify_response(payload)
        self.assertEqual(result.fields["ecu_id"], "8F12783007")
        self.assertEqual(result.fields["sysid"], "A21011")
        self.assertEqual(result.fields["flag_bytes"], 32)
        self.assertNotIn("is not 41, 57 or 105", result.detail)

    def test_an_odd_init_length_is_called_out(self):
        result = tester.classify_response(bytes.fromhex("EAA210118F12783007") + bytes(10))
        self.assertIn("is not 41, 57 or 105", result.detail)

    def test_obd_requests_and_responses(self):
        request = tester.classify_request(bytes.fromhex("010C0D"))
        self.assertEqual((request.protocol, request.fields["pids"]), (tester.OBD, [0x0C, 0x0D]))
        response = tester.classify_response(bytes.fromhex("410C0FA0"))
        self.assertEqual(response.fields, {"pid": 0x0C, "data": "0FA0"})
        self.assertTrue(tester.classify_request(bytes.fromhex("04")).write)

    def test_the_vin_is_redacted_and_the_cal_id_is_not(self):
        vin = tester.classify_response(bytes.fromhex("490201") + b"1" * 17)
        self.assertTrue(vin.sensitive)
        self.assertNotIn("111", vin.detail)
        self.assertNotIn("111", json.dumps(vin.to_dict()))
        cal = tester.classify_response(bytes.fromhex("490401") + b"AE5Q100V" + bytes(8))
        self.assertFalse(cal.sensitive)
        self.assertIn("AE5Q100V", cal.detail)

    def test_uds_and_negative_responses(self):
        session = tester.classify_request(bytes.fromhex("1003"))
        self.assertEqual((session.protocol, session.fields["session"]), (tester.UDS, 3))
        rmba = tester.classify_request(bytes.fromhex("2314FFFF3000"))
        self.assertEqual((rmba.protocol, rmba.service), (tester.UDS, 0x23))
        nrc = tester.classify_response(bytes.fromhex("7FA822"))
        self.assertEqual(nrc.protocol, tester.NEGATIVE)
        self.assertEqual(nrc.fields, {"rejected_service": 0xA8, "code": 0x22})
        self.assertIn("conditionsNotCorrect", nrc.detail)

    def test_unknown_services_stay_unknown(self):
        self.assertEqual(tester.classify_request(bytes.fromhex("C1020304")).protocol, tester.UNKNOWN)
        self.assertEqual(tester.classify_response(bytes.fromhex("01020304")).protocol, tester.UNKNOWN)


class AnalysisTests(unittest.TestCase):
    def test_a_capture_with_no_tester_is_silent(self):
        report = tester.analyze(broadcast(0), "00-ign-on-no-ap")
        self.assertEqual(report.verdict(), tester.VERDICT_SILENT)
        self.assertEqual(report.exchanges, [])
        self.assertEqual(sorted(report.ids), [0x140, 0x360])

    def test_an_ssm_session_is_classified_with_its_ecu_id_and_addresses(self):
        frames = broadcast(0, count=60)
        frames += ssm_init_exchange(100000)
        for index in range(10):
            frames += ssm_read_exchange(200000 + index * 50000, [0x00000E, 0x00000F, 0x000008], [0x0C, 0x80, 0x62])
        frames.sort(key=lambda item: item.t_us)
        baseline = frozenset(frame.frame_id for frame in broadcast(0))
        report = tester.analyze(frames, "04-gauges", baseline)
        self.assertEqual(report.verdict(), "SSM over CAN")
        self.assertEqual(report.new_ids, [0x7E0, 0x7E8])
        self.assertEqual(report.ecu_ids, ["8F12783007"])
        self.assertEqual(report.address_sets, [[0x00000E, 0x00000F, 0x000008]])
        self.assertEqual(len(report.exchanges), 11)
        self.assertEqual(report.unanswered, [])
        self.assertAlmostEqual(report.request_rate_hz(), 10 / 0.55, places=2)
        self.assertEqual(report.anomalies, [])
        # The init's flow control from the tester, and the ECU's for each of the ten reads.
        self.assertEqual(len(report.flow_controls), 11)
        self.assertEqual(sum(1 for item in report.flow_controls if item.frame_id == 0x7E8), 10)
        latency = report.latency_us()
        self.assertEqual(latency[0], 3000)
        self.assertEqual(report.service_counts(), {"SSM A8 read addresses": 10, "SSM AA ECU init": 1})
        text = tester.format_report(report)
        self.assertIn("verdict: SSM over CAN", text)
        self.assertIn("SSM ECU ID(s): 8F12783007", text)
        self.assertIn("new IDs vs baseline: 7E0 7E8", text)

    def test_an_obd_session_and_a_functional_request(self):
        frames = obd_exchange(0, 0x7DF, "0100", "4100BE1FA813") + obd_exchange(100000, 0x7E0, "010C", "410C0FA0")
        report = tester.analyze(frames, "obd")
        self.assertEqual(report.verdict(), "OBD-II")
        self.assertEqual(len(report.exchanges), 2)
        self.assertTrue(all(exchange.answered for exchange in report.exchanges))

    def test_mixed_and_unrecognised_verdicts(self):
        frames = obd_exchange(0, 0x7E0, "0902", "490201313131313131") + ssm_read_exchange(50000, [0x00000E], [0x0C])
        report = tester.analyze(frames, "mixed")
        self.assertEqual(report.verdict(), "mixed: OBD-II, SSM over CAN")
        self.assertTrue(report.sensitive)
        unknown = tester.analyze([frame(0, 0x7E0, "03C1020300000000")], "odd")
        self.assertEqual(unknown.verdict(), tester.VERDICT_UNRECOGNISED)
        self.assertEqual(len(unknown.unanswered), 1)

    def test_a_write_is_counted(self):
        frames = [frame(0, 0x7E0, "05B8000060400000"), frame(2000, 0x7E8, "02F8400000000000")]
        report = tester.analyze(frames, "reset")
        self.assertEqual(len(report.writes), 1)
        self.assertEqual(report.to_dict()["writes"], 1)

    def test_a_negative_response_pairs_with_its_request(self):
        frames = [frame(0, 0x7E0, "05A800FF5AB40000"), frame(2000, 0x7E8, "037FA82200000000")]
        report = tester.analyze(frames, "nrc")
        self.assertEqual(len(report.exchanges), 1)
        self.assertEqual(report.exchanges[0].responses[0][1].protocol, tester.NEGATIVE)
        self.assertEqual(report.verdict(), "SSM over CAN")


class CommandLineTests(unittest.TestCase):
    def write_capture(self, directory, name, frames):
        path = os.path.join(directory, name)
        with open(path, "w", encoding="ascii") as handle:
            for item in sorted(frames, key=lambda item: item.t_us):
                handle.write(item.format_line() + "\n")
        return path

    def test_a_session_directory_is_read_with_its_baseline_and_notes(self):
        with tempfile.TemporaryDirectory() as directory:
            self.write_capture(directory, "00-ign-on-no-ap.log", broadcast(1700000000000000))
            frames = broadcast(1700000010000000) + ssm_init_exchange(1700000010100000)
            frames += ssm_read_exchange(1700000010300000, [0x00000E], [0x0C])
            self.write_capture(directory, "02-ap-boot.log", frames)
            vin = obd_exchange(1700000020000000, 0x7E0, "0902", "490201313131313131")
            self.write_capture(directory, "09-vin.log", broadcast(1700000020000000) + vin)
            with open(os.path.join(directory, "session.json"), "w", encoding="utf-8") as handle:
                json.dump(
                    {
                        "format": "obduck/sniff-session/v1",
                        "accessport": {"model": "AP3-SUB-003", "logging_type": "unknown"},
                        "phases": [{"file": "02-ap-boot.log", "note": "menu reached in 8 s", "started_at": "x"}],
                    },
                    handle,
                )
            completed = support.run_tool("classify_tester.py", directory)
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertIn("baseline: 00-ign-on-no-ap.log", completed.stdout)
            self.assertIn("Accessport: model AP3-SUB-003", completed.stdout)
            self.assertIn("== 00-ign-on-no-ap.log", completed.stdout)
            self.assertIn(tester.VERDICT_SILENT, completed.stdout)
            self.assertIn("verdict: SSM over CAN", completed.stdout)
            self.assertIn("new IDs vs baseline: 7E0 7E8", completed.stdout)
            self.assertIn("note: menu reached in 8 s", completed.stdout)
            self.assertIn("VIN (redacted)", completed.stdout)
            self.assertNotIn("31313131", completed.stdout)
            self.assertNotIn("11111", completed.stdout)

            as_json = support.run_tool("classify_tester.py", directory, "--json")
            self.assertEqual(as_json.returncode, 0, as_json.stderr)
            payload = json.loads(as_json.stdout)
            self.assertEqual(payload["baseline"], "00-ign-on-no-ap.log")
            self.assertEqual([phase["name"] for phase in payload["phases"]], ["00-ign-on-no-ap.log", "02-ap-boot.log", "09-vin.log"])
            self.assertEqual(payload["phases"][1]["ecu_ids"], ["8F12783007"])
            self.assertEqual(payload["phases"][1]["note"], "menu reached in 8 s")
            self.assertTrue(payload["phases"][2]["sensitive"])
            self.assertNotIn("11111", as_json.stdout)

    def test_an_empty_capture_is_reported_not_fatal(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "03-empty.log")
            open(path, "w").close()
            completed = support.run_tool("classify_tester.py", path)
            self.assertEqual(completed.returncode, 0, completed.stderr)
            self.assertIn("contains no CAN frames", completed.stdout)


if __name__ == "__main__":
    unittest.main()
