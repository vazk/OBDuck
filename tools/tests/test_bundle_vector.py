"""schema/testvectors/provisioning_bundle_v1.json (D-068, D-084, D-086).

The endpoints that must pass this vector are the firmware validator and the Console's bundle
builder. This test is neither. It checks that the committed file says what it claims: every
case's bytes are protoc's encoding of its text, and every rejected case breaks the rule it names.
"""

import json
import os
import shutil
import subprocess
import unittest

import support

VECTOR = os.path.join(support.VECTORS, "provisioning_bundle_v1.json")
MESSAGE = "obduck.provisioning.ProvisioningBundle"


def protoc_encode(text):
    completed = subprocess.run(
        ["protoc", "--proto_path=" + support.SCHEMA_DIR, "--encode=" + MESSAGE,
         os.path.join(support.SCHEMA_DIR, "provisioning.proto")],
        input=text.encode("utf-8"), capture_output=True, check=True)
    return completed.stdout.hex()


def roster_of(text):
    """Each roster entry's factory_mac and logical_address lines, from protoc text."""
    entries = []
    for block in text.split("roster {")[1:]:
        body = block.split("}", 1)[0]
        lines = dict(line.strip().split(": ", 1) for line in body.strip().splitlines())
        entries.append(lines)
    return entries


class BundleVectorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with open(VECTOR, "r", encoding="utf-8") as handle:
            cls.document = json.load(handle)

    @unittest.skipIf(shutil.which("protoc") is None, "protoc is not installed")
    def test_every_case_is_protocs_encoding_of_its_text(self):
        for entry in self.document["cases"] + self.document["rejected"]:
            self.assertEqual(protoc_encode(entry["protoc_text"]), entry["encoded_hex"],
                             entry["name"])

    def test_names_are_unique(self):
        names = [entry["name"] for entry in self.document["cases"] + self.document["rejected"]]
        self.assertEqual(len(names), len(set(names)))

    def test_a_repeated_mac_is_refused_at_its_second_entry(self):
        # D-086 item 7: MAC_CONFLICT, at the second entry. The case breaks only that rule: its
        # device IDs and its addresses are distinct.
        entry = next(entry for entry in self.document["rejected"]
                     if entry["name"] == "roster_naming_one_mac_twice")
        self.assertEqual((entry["error"], entry["roster_index"]), ("MAC_CONFLICT", 1))
        roster = roster_of(entry["protoc_text"])
        self.assertEqual(len(roster), 2)
        self.assertEqual(roster[0]["factory_mac"], roster[1]["factory_mac"])
        self.assertNotEqual(roster[0]["device_id"], roster[1]["device_id"])
        self.assertNotEqual(roster[0]["logical_address"], roster[1]["logical_address"])


if __name__ == "__main__":
    unittest.main()
