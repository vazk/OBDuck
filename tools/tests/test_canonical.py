"""The dictionary identity: stable across runs, moves when the contract moves."""

import os
import tempfile
import unittest

import support

from obduck_schema import canonical, model


class CanonicalDecimalTests(unittest.TestCase):
    def test_normalises_authored_spelling(self):
        cases = {
            "0.250": "0.25",
            "0.25": "0.25",
            "+3": "3",
            "3": "3",
            "10.0": "10",
            "-0": "0",
            "-0.0": "0",
            "007": "7",
            "-2.500": "-2.5",
        }
        for authored, expected in cases.items():
            self.assertEqual(model.canonical_decimal(authored), expected, authored)

    def test_no_float_formatting_is_involved(self):
        # 0.1 has no exact binary representation. Parsing and reprinting it is
        # where language-dependent formatting would leak into the identity.
        self.assertEqual(model.canonical_decimal("0.1000"), "0.1")


class IdentityStabilityTests(unittest.TestCase):
    def setUp(self):
        self.dictionary = model.load_dictionary(support.SIGNALS)

    def test_hash_is_stable_across_runs(self):
        first = canonical.identity(model.load_dictionary(support.SIGNALS))
        second = canonical.identity(model.load_dictionary(support.SIGNALS))
        self.assertEqual(first[0], second[0])
        self.assertEqual(first[1], second[1])

    def test_hash_matches_the_generated_artifact(self):
        _data, digest = canonical.identity(self.dictionary)
        artifact = support.read(
            os.path.join(support.SCHEMA_DIR, "generated", "sigdict_canonical_v1.txt")
        )
        self.assertEqual(artifact, _data.decode("ascii"))
        header = support.read(
            os.path.join(support.SCHEMA_DIR, "generated", "sigdict_generated.h")
        )
        self.assertIn(digest, header)

    def test_description_is_not_part_of_the_identity(self):
        before = canonical.identity(self.dictionary)[1]
        self.dictionary.signals[0].description = "a completely different sentence"
        after = canonical.identity(self.dictionary)[1]
        self.assertEqual(before, after)

    def test_unit_change_moves_the_identity(self):
        before = canonical.identity(self.dictionary)[1]
        self.dictionary.signals[3].unit = "kPa"
        self.assertNotEqual(before, canonical.identity(self.dictionary)[1])

    def test_max_age_change_moves_the_identity(self):
        before = canonical.identity(self.dictionary)[1]
        self.dictionary.signals[0].max_age_ms += 1
        self.assertNotEqual(before, canonical.identity(self.dictionary)[1])

    def test_yaml_key_order_does_not_change_the_identity(self):
        original = support.read(os.path.join(support.SLOT_FIXTURES, "baseline.yaml"))
        reordered = original.replace(
            """  - slot: 0
    name: engine_rpm
    unit: rpm
    type: f32
    group: passive_engine
    max_age_ms: 200
    log_hz: 50""",
            """  - slot: 0
    unit: rpm
    log_hz: 50
    name: engine_rpm
    max_age_ms: 200
    group: passive_engine
    type: f32""",
        )
        self.assertNotEqual(original, reordered)
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "reordered.yaml")
            support.write(path, reordered)
            first = canonical.identity(
                model.load_dictionary(os.path.join(support.SLOT_FIXTURES, "baseline.yaml"))
            )[1]
            second = canonical.identity(model.load_dictionary(path))[1]
        self.assertEqual(first, second)

    def test_trailing_zeros_do_not_change_the_identity(self):
        original = support.read(os.path.join(support.SLOT_FIXTURES, "baseline.yaml"))
        respelled = original.replace("rate_hz: 50", "rate_hz: 50.000").replace(
            "log_hz: 50", "log_hz: +50.0"
        )
        self.assertNotEqual(original, respelled)
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "respelled.yaml")
            support.write(path, respelled)
            first = canonical.identity(
                model.load_dictionary(os.path.join(support.SLOT_FIXTURES, "baseline.yaml"))
            )[1]
            second = canonical.identity(model.load_dictionary(path))[1]
        self.assertEqual(first, second)


class CanonicalParseTests(unittest.TestCase):
    def setUp(self):
        self.text = canonical.serialize(model.load_dictionary(support.SIGNALS)).decode("ascii")

    def test_accepts_the_real_thing(self):
        entries = canonical.parse(self.text)
        self.assertEqual(entries[0][0], "dictionary.name")
        self.assertTrue(any(key.endswith(".source") for key, _value in entries))

    def test_rejects_crlf(self):
        with self.assertRaises(ValueError):
            canonical.parse(self.text.replace("\n", "\r\n"))

    def test_rejects_missing_final_newline(self):
        with self.assertRaises(ValueError):
            canonical.parse(self.text.rstrip("\n"))

    def test_rejects_unknown_canonical_form(self):
        with self.assertRaises(ValueError):
            canonical.parse(self.text.replace(canonical.CANONICAL_TAG, "something/else/v9", 1))

    def test_rejects_trailing_whitespace(self):
        with self.assertRaises(ValueError):
            canonical.parse(self.text.replace("\n", "  \n", 1))

    def test_rejects_non_ascii(self):
        with self.assertRaises(ValueError):
            canonical.parse("obduck/sigdict-canonical/v1\nname=°C\n".encode("utf-8"))


if __name__ == "__main__":
    unittest.main()
