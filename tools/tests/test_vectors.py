"""The vector runner, including proof that it can fail.

MVP-PLAN.md step 2 exit criterion: "A deliberately invalid firmware vector fails
the firmware runner." This is the host/Python half of that: the same corpus, the
same negative cases, and a corrupted copy that must be rejected.
"""

import json
import os
import unittest

import support

INVALID_VECTORS = os.path.join(support.TESTDATA, "invalid_vectors")


class VectorRunnerTests(unittest.TestCase):
    def test_the_committed_corpus_passes(self):
        completed = support.run_tool("run_vectors.py")
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)
        self.assertIn("OK", completed.stdout)

    def test_a_deliberately_invalid_corpus_fails(self):
        completed = support.run_tool("run_vectors.py", "--vectors", INVALID_VECTORS)
        self.assertEqual(completed.returncode, 1, completed.stdout + completed.stderr)
        output = completed.stdout + completed.stderr
        self.assertIn("identity/sha256", output)
        self.assertIn("decode/coolant_c", output)
        self.assertIn("decode/negative/short_dbc_frame", output)
        self.assertIn("tombstone/sha256", output)

    def test_the_invalid_corpus_says_so_in_the_file(self):
        for name in os.listdir(INVALID_VECTORS):
            document = json.loads(support.read(os.path.join(INVALID_VECTORS, name)))
            self.assertIn("deliberately_invalid", document, name)
            self.assertTrue(document["invalidations"], name)

    def test_the_invalid_corpus_is_derived_from_the_current_vectors(self):
        # A hand-corrupted copy rots silently the moment the dictionary hash
        # moves: the runner then fails for staleness rather than for the
        # corruptions the file documents, and the step-2 exit criterion stops
        # proving what it claims. tools/make_invalid_vectors.py derives it.
        completed = support.run_tool("make_invalid_vectors.py", "--check")
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def test_the_invalid_corpus_fails_only_in_the_documented_ways(self):
        # Every failure the runner reports must be one the corpus claims. A
        # fourth finding means something drifted, not that the fixture works.
        completed = support.run_tool("run_vectors.py", "--vectors", INVALID_VECTORS)
        self.assertEqual(completed.returncode, 1, completed.stdout + completed.stderr)
        summary = (completed.stdout + completed.stderr).splitlines()[0]
        self.assertIn("4 failed", summary, completed.stdout + completed.stderr)


class VectorContentTests(unittest.TestCase):
    def setUp(self):
        self.identity = json.loads(
            support.read(os.path.join(support.VECTORS, "sigdict_identity_v1.json"))
        )
        self.decode = json.loads(
            support.read(os.path.join(support.VECTORS, "signal_decode_v1.json"))
        )

    def test_every_vector_file_carries_negative_cases(self):
        self.assertTrue(self.identity["negative"])
        self.assertTrue(self.decode["negative"])

    def test_negative_cases_state_an_expectation_and_a_reason(self):
        for document in (self.identity, self.decode):
            for case in document["negative"]:
                self.assertIn(case["expect"], ("reject", "ignore", "hash_differs"))
                self.assertTrue(case["reason"].strip())

    def test_the_decode_vector_declares_that_it_is_provisional(self):
        self.assertTrue(self.decode["provisional"])
        self.assertIn("placeholder", self.decode["provisional_note"].lower())

    def test_the_decode_vector_binds_to_a_dictionary(self):
        self.assertEqual(
            self.decode["dictionary_sha256_hex"],
            self.identity["expected"]["canonical_sha256_hex"],
        )

    def test_every_active_slot_has_a_decode_case(self):
        slots = {
            entry["slot"]
            for entry in self.identity["expected"]["slots"]
            if entry["status"] == "active"
        }
        covered = {case["expect"]["slot"] for case in self.decode["cases"]}
        self.assertEqual(slots, covered)

    def test_the_pre_existing_vectors_are_untouched(self):
        # Both were verified against their specifications before this work
        # started. Nothing here may rewrite them.
        for name in ("pair_root_kdf_v1.json", "usb_framing_v1.json"):
            document = json.loads(support.read(os.path.join(support.VECTORS, name)))
            self.assertIn("spec", document)
            self.assertNotIn("generated_by", document)


if __name__ == "__main__":
    unittest.main()
