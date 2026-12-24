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

    def filler_signals(self, slots, group="passive_engine"):
        entries = []
        for index in slots:
            entries.append(
                "  - slot: {0}\n"
                "    name: filler_{0}\n"
                "    unit: rpm\n"
                "    type: f32\n"
                "    group: {1}\n"
                "    max_age_ms: 200\n"
                "    log_hz: 1\n"
                "    source: {{kind: dbc_signal, message: ENGINE_DATA, signal: S{0}}}\n".format(
                    index, group
                )
            )
        return "\n".join(entries)

    def with_signals(self, slots):
        return self.baseline.split("signals:\n")[0] + "signals:\n" + self.filler_signals(slots)

    # D-055 and docs/14-wire-format.md: a topic carries at most 16 slots, indices 0 to 15.
    # Invariant 7 makes an accepted slot permanent, so an index the wire cannot carry is an
    # error at the source, not a warning.

    def test_accepts_slot_15_the_last_legal_index(self):
        dictionary = self.load(self.with_signals(range(16)))
        self.assertEqual(len(dictionary.active_signals), 16)

    def test_rejects_slot_16(self):
        self.expect_rejection(self.with_signals(range(17)), "slot 16 is beyond the 16-slot topic")

    def test_rejects_slot_20_even_with_few_signals(self):
        # The bound is the index, not the count: three signals with one at slot 20 is still a
        # dictionary the wire cannot carry.
        self.expect_rejection(self.with_signals([0, 1, 20]), "slot 20 is beyond the 16-slot topic")

    # The remaining v1 bounds are the Gauge's allocation limits, stated in the grammar in
    # docs/14-wire-format.md. A dictionary the toolchain accepts must not be one every Gauge
    # refuses for a size it could have known.

    def test_rejects_a_revision_above_16_bits(self):
        self.expect_rejection(
            self.baseline.replace("revision: 1\n", "revision: 65536\n"), "outside 0..65535"
        )

    def test_accepts_the_largest_16_bit_revision(self):
        dictionary = self.load(self.baseline.replace("revision: 1\n", "revision: 65535\n"))
        self.assertEqual(dictionary.revision, 65535)

    def test_rejects_more_than_eight_acquisition_groups(self):
        groups = "".join(
            "  - name: extra_group_{0}\n    rate_hz: 1\n".format(index) for index in range(7)
        )
        text = self.baseline.replace("  - name: polled_obd\n", groups + "  - name: polled_obd\n")
        self.expect_rejection(text, "more than 8 acquisition groups")

    def test_accepts_exactly_eight_acquisition_groups(self):
        groups = "".join(
            "  - name: extra_group_{0}\n    rate_hz: 1\n".format(index) for index in range(6)
        )
        dictionary = self.load(
            self.baseline.replace("  - name: polled_obd\n", groups + "  - name: polled_obd\n")
        )
        self.assertEqual(len(dictionary.groups), 8)

    def test_rejects_a_signal_name_longer_than_39_bytes(self):
        long_name = "n" + "x" * 39  # 40 bytes
        self.expect_rejection(
            self.baseline.replace("name: engine_rpm\n", "name: {0}\n".format(long_name)),
            "longer than 39 bytes",
        )

    def test_accepts_a_39_byte_signal_name(self):
        long_name = "n" + "x" * 38
        dictionary = self.load(
            self.baseline.replace("name: engine_rpm\n", "name: {0}\n".format(long_name))
        )
        self.assertEqual(dictionary.signals[0].name, long_name)

    def test_rejects_a_dictionary_name_longer_than_39_bytes(self):
        long_name = "d" + "x" * 39
        self.expect_rejection(
            self.baseline.replace("name: fixture_baseline\n", "name: {0}\n".format(long_name)),
            "longer than 39 bytes",
        )

    def test_rejects_a_group_name_longer_than_31_bytes(self):
        long_name = "g" + "x" * 31  # 32 bytes
        text = self.baseline.replace("  - name: polled_obd\n", "  - name: {0}\n".format(long_name))
        text = text.replace("group: polled_obd\n", "group: {0}\n".format(long_name))
        self.expect_rejection(text, "longer than 31 bytes")

    def test_retired_in_must_be_an_unsigned_integer_revision(self):
        # D-062: the retirement point is registry provenance and is compared there, so it
        # has one spelling. Free text would put the ambiguity in the registry instead.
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
    type: bool
    retired_in: fixture revision 2
    note: prose where a revision number belongs""",
        )
        self.expect_rejection(text, "expected an unsigned decimal integer")

    def test_retired_in_is_refused_on_an_active_signal(self):
        text = self.baseline.replace(
            "    source: {kind: dbc_signal, message: ENGINE_DATA, signal: EngineSpeed}\n",
            "    source: {kind: dbc_signal, message: ENGINE_DATA, signal: EngineSpeed}\n"
            "    retired_in: 2\n",
        )
        self.expect_rejection(text, "retired_in")

    def test_every_registered_unit_fits_the_gauge_buffer(self):
        for unit in model.UNIT_REGISTRY:
            self.assertLessEqual(len(unit), model.MAX_UNIT_BYTES, unit)


class GroupAgeWarningTests(unittest.TestCase):
    """D-084 rule 2: a group whose members declare different ages warns, never fails."""

    def setUp(self):
        self.baseline = support.read(BASELINE)
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)

    def load(self, text):
        path = os.path.join(self.directory.name, "candidate.yaml")
        support.write(path, text)
        return model.load_dictionary(path)

    def test_the_placeholder_dictionary_warns_once_for_polled_obd(self):
        dictionary = model.load_dictionary(support.SIGNALS)
        self.assertEqual(len(dictionary.warnings), 1, dictionary.warnings)
        warning = dictionary.warnings[0]
        self.assertIn("polled_obd", warning)
        for age in ("1500", "2000", "5000"):
            self.assertIn(age, warning)
        self.assertNotIn("passive_engine", warning)

    def test_a_group_whose_members_agree_does_not_warn(self):
        text = self.baseline.replace("max_age_ms: 5000", "max_age_ms: 2000")
        self.assertEqual(self.load(text).warnings, [])

    def test_the_warning_names_the_smallest_age_as_the_one_that_blanks_the_group(self):
        warning = self.load(self.baseline).warnings[0]
        self.assertIn("polled_obd", warning)
        self.assertIn("stale after 2000 ms", warning)

    def test_the_warning_does_not_change_the_dictionary_hash(self):
        from obduck_schema import canonical

        warned = self.load(self.baseline)
        self.assertEqual(len(warned.warnings), 1)
        _, before = canonical.identity(warned)
        warned.warnings = []
        _, after = canonical.identity(warned)
        self.assertEqual(before, after)

    def test_gen_schema_check_prints_the_warning_and_still_passes(self):
        result = support.run_tool("gen_schema.py", "--check")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr.count("gen_schema: warning:"), 1, result.stderr)
        self.assertIn("polled_obd", result.stderr)

    def test_check_slots_still_passes_with_the_warning(self):
        result = support.run_tool("check_slots.py", "--no-git")
        self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
