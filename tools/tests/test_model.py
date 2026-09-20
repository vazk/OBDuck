"""signals.yaml validation: the errors a human will actually make."""

import os
import tempfile
import unittest

import support

from obduck_schema import model

BASELINE = os.path.join(support.SLOT_FIXTURES, "baseline.yaml")


class ValidationTests(unittest.TestCase):
    def setUp(self):
        self.baseline = support.read(BASELINE)
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def load(self, text):
        path = os.path.join(self.directory.name, "candidate.yaml")
        support.write(path, text)
        return model.load_dictionary(path)

    def expect_rejection(self, text, fragment):
        with self.assertRaises(model.SchemaError) as caught:
            self.load(text)
        self.assertIn(fragment, str(caught.exception))

    def test_baseline_loads(self):
        dictionary = self.load(self.baseline)
        self.assertEqual(len(dictionary.active_signals), 3)

    def test_rejects_unknown_key(self):
        self.expect_rejection(
            self.baseline.replace("    log_hz: 50", "    log_hz: 50\n    colour: red"),
            "unknown key",
        )

    def test_rejects_unknown_unit(self):
        self.expect_rejection(self.baseline.replace("unit: degC", "unit: degF"), "units registry")

    def test_rejects_descending_slot_order(self):
        text = self.baseline.replace("  - slot: 1\n", "  - slot: 9\n").replace(
            "  - slot: 2\n", "  - slot: 1\n"
        )
        self.expect_rejection(text, "ascending slot order")

    def test_rejects_duplicate_name(self):
        self.expect_rejection(
            self.baseline.replace("name: coolant_c", "name: engine_rpm"), "already used by slot"
        )

    def test_rejects_stale_sentinel_as_max_age(self):
        self.expect_rejection(self.baseline.replace("max_age_ms: 200", "max_age_ms: 65535"), "outside")

    def test_rejects_zero_max_age(self):
        self.expect_rejection(self.baseline.replace("max_age_ms: 200", "max_age_ms: 0"), "outside")

    def test_rejects_exponent_notation(self):
        self.expect_rejection(self.baseline.replace("log_hz: 50", "log_hz: 5e1"), "without an exponent")

    def test_rejects_non_ascii(self):
        self.expect_rejection(self.baseline.replace("unit: degC", 'unit: "°C"'), "US-ASCII only")

    def test_rejects_unknown_acquisition_group(self):
        self.expect_rejection(
            self.baseline.replace("group: passive_engine", "group: passive_typo"),
            "unknown acquisition group",
        )

    def test_rejects_bool_signal_with_a_physical_unit(self):
        self.expect_rejection(
            self.baseline.replace("    name: mil_on\n    unit: bool", "    name: mil_on\n    unit: V"),
            "bool signal must carry unit 'bool'",
        )

    def test_rejects_provisional_without_a_reason(self):
        self.expect_rejection(
            self.baseline.replace(
                "provisional_reason: Test fixture. Never a real dictionary.",
                'provisional_reason: ""',
            ),
            "must say why",
        )

    def test_retired_signal_needs_a_tombstone_record(self):
        text = self.baseline.replace(
            """  - slot: 2
    name: mil_on
    unit: bool
    type: bool
    group: polled_obd
    max_age_ms: 5000
    log_hz: 1
    source: {kind: obd_pid, mode: 0x01, pid: 0x01, bit: 7}""",
            """  - slot: 2
    status: retired
    name: mil_on
    unit: bool
    type: bool""",
        )
        self.expect_rejection(text, "missing key(s): retired_in, note")

    def test_rejects_a_topic_beyond_the_rt_bitmap(self):
        entries = []
        for index in range(model.MAX_SLOTS_PER_TOPIC + 1):
            entries.append(
                "  - slot: {0}\n"
                "    name: filler_{0}\n"
                "    unit: rpm\n"
                "    type: f32\n"
                "    group: passive_engine\n"
                "    max_age_ms: 200\n"
                "    log_hz: 1\n"
                "    source: {{kind: dbc_signal, message: ENGINE_DATA, signal: S{0}}}\n".format(
                    index
                )
            )
        text = self.baseline.split("signals:\n")[0] + "signals:\n" + "\n".join(entries)
        self.expect_rejection(text, "beyond the 32-slot RT `present` bitmap")


if __name__ == "__main__":
    unittest.main()
