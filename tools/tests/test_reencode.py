"""tools/vectors/reencode.py: the corpora's bytes are their protoc text's.

`make schema-test` runs the tool's --check mode over the three committed corpora, so a
protoc_text edited without its bytes, or bytes edited without their text, fails here. The other
tests show the tool finds and repairs each kind of value it owns, on a copy.
"""

import copy
import importlib.util
import io
import json
import os
import shutil
import tempfile
import unittest

import support

TOOL = os.path.join(support.TOOLS_DIR, "vectors", "reencode.py")
SPEC = importlib.util.spec_from_file_location("reencode", TOOL)
reencode = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(reencode)

NEEDS_PROTOC = unittest.skipIf(shutil.which("protoc") is None, "protoc is not installed")


def load(name):
    with open(os.path.join(support.VECTORS, name), "r", encoding="utf-8") as handle:
        return json.load(handle)


@NEEDS_PROTOC
class ReencodeTests(unittest.TestCase):
    def test_the_committed_corpora_are_current(self):
        completed = support.run_tool(os.path.join("vectors", "reencode.py"), "--check")
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def test_every_kind_of_slot_is_found(self):
        kinds = set()
        for name in reencode.CORPORA:
            for slot in reencode.slots_of(load(name)):
                kinds.add((name, slot.key, slot.message, slot.bundle))
        self.assertIn(("usb_messages_v1.json", "encoded_hex", "obduck.usb.HelloRequest", False),
                      kinds)
        self.assertIn(("usb_exchanges_v1.json", "payload_hex", "obduck.usb.HelloRequest", False),
                      kinds)
        self.assertIn(("usb_exchanges_v1.json", "hex", "obduck.usb.HelloResponse", False), kinds)
        self.assertIn(("usb_exchanges_v1.json", "encoded_hex", reencode.BUNDLE, True), kinds)
        self.assertIn(("command_authority_v1.json", "payload_hex", reencode.COMMAND_REQUEST,
                       False), kinds)
        self.assertIn(("command_authority_v1.json", "response_hex", reencode.COMMAND_RESPONSE,
                       False), kinds)

    def test_a_stale_value_of_each_kind_is_found_and_rewritten(self):
        # A slice of each corpus, so the four passes below stay quick.
        documents = {name: load(name) for name in reencode.CORPORA}
        documents["usb_messages_v1.json"]["cases"] = documents["usb_messages_v1.json"]["cases"][:2]
        exchange = documents["usb_exchanges_v1.json"]
        exchange["scenarios"] = exchange["scenarios"][:1]
        exchange["fixture"]["bundles"] = {"B7": exchange["fixture"]["bundles"]["B7"]}
        command = documents["command_authority_v1.json"]
        command["scenarios"] = command["scenarios"][:1]
        originals = copy.deepcopy(documents)
        # One value of each kind, made stale.
        documents["usb_messages_v1.json"]["cases"][1]["encoded_hex"] = "00"
        step = exchange["scenarios"][0]["steps"][0]
        step["request"]["payload_hex"] = "00"
        step["response"]["hex"] = "00"
        bundle = exchange["fixture"]["bundles"]["B7"]
        bundle["encoded_hex"] = "00"
        bundle["sha256_hex"] = "00"
        bundle["length"] = 1
        request = next(entry for scenario in command["scenarios"] for entry in scenario["steps"]
                       if entry.get("op") == "request" and "response_hex" in entry["expect"])
        request["payload_hex"] = "00"
        request["expect"]["response_hex"] = "00"

        with tempfile.TemporaryDirectory() as directory:
            paths = []
            for name, document in documents.items():
                path = os.path.join(directory, name)
                with open(path, "w", encoding="utf-8") as handle:
                    handle.write(reencode.dump(document))
                paths.append(path)
            out = io.StringIO()
            self.assertEqual(reencode.run(paths, check=True, out=out), 1)
            report = out.getvalue()
            for fragment in ("cases[1].encoded_hex", ".request.payload_hex", ".response.hex",
                             "bundles.B7.encoded_hex", "bundles.B7.sha256_hex",
                             "bundles.B7.length", ".expect.response_hex"):
                self.assertIn(fragment, report)
            self.assertEqual(report.count("command_authority_v1.json: stale"), 2)
            # --check changes nothing; the rewrite restores exactly the committed files.
            self.assertEqual(reencode.run(paths, check=True, out=io.StringIO()), 1)
            self.assertEqual(reencode.run(paths, check=False, out=io.StringIO()), 0)
            for name, path in zip(documents, paths):
                with open(path, "r", encoding="utf-8") as handle:
                    self.assertEqual(handle.read(), reencode.dump(originals[name]), name)
            self.assertEqual(reencode.run(paths, check=True, out=io.StringIO()), 0)

    def test_a_hand_built_payload_is_left_alone(self):
        document = {"request": {"message": "obduck.usb.HelloRequest", "payload_note": "by hand",
                                "payload_hex": "ff"}}
        self.assertEqual(reencode.slots_of(document), [])

    def test_text_protoc_refuses_is_an_error_not_a_value(self):
        document = {"message": "obduck.usb.HelloRequest", "protoc_text": "no_such_field: 1",
                    "encoded_hex": ""}
        with self.assertRaises(ValueError):
            reencode.reencode_document(document)


if __name__ == "__main__":
    unittest.main()
