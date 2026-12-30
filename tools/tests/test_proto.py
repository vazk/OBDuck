"""control.proto and admin.proto: they compile, nothing in them can allocate at decode time, and
admin.proto encodes every body of vector classes 10 and 11."""

import json
import os
import re
import shutil
import subprocess
import tempfile
import unittest

import support

import check_proto_options

CONTROL_PROTO = os.path.join(support.SCHEMA_DIR, "control.proto")
CONTROL_OPTIONS = os.path.join(support.SCHEMA_DIR, "control.options")


@unittest.skipIf(shutil.which("protoc") is None, "protoc is not installed")
class ProtoOptionTests(unittest.TestCase):
    def test_the_committed_proto_passes(self):
        completed = support.run_tool("check_proto_options.py")
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def test_an_unbounded_field_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            proto = os.path.join(directory, "control.proto")
            options = os.path.join(directory, "control.options")
            support.write(
                proto,
                support.read(CONTROL_PROTO).replace(
                    "message LogStatus {", "message LogStatus {\n    string unbounded = 30;"
                ),
            )
            shutil.copy(CONTROL_OPTIONS, options)
            completed = support.run_tool(
                "check_proto_options.py", "--schema-dir", directory, "--proto", proto
            )
        self.assertEqual(completed.returncode, 1)
        self.assertIn("no max_size", completed.stderr)

    def test_an_options_line_naming_nothing_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            proto = os.path.join(directory, "control.proto")
            options = os.path.join(directory, "control.options")
            shutil.copy(CONTROL_PROTO, proto)
            support.write(
                options,
                support.read(CONTROL_OPTIONS) + "\nobduck.ctl.LogStatus.no_such_field max_size:8\n",
            )
            completed = support.run_tool(
                "check_proto_options.py", "--schema-dir", directory, "--proto", proto
            )
        self.assertEqual(completed.returncode, 1)
        self.assertIn("names no field", completed.stderr)

    def test_fixed_size_fields_use_the_sizes_the_wire_format_fixes(self):
        entries, problems = check_proto_options.load_options(CONTROL_OPTIONS)
        self.assertEqual(problems, [])
        expected = {
            "obduck.ctl.CommandRequest.sender_id": "16",
            "obduck.ctl.CommandRequest.boot_nonce": "16",
            "obduck.ctl.StatusReport.project_id": "16",
            "obduck.ctl.StatusReport.boot_nonce": "16",
            "obduck.ctl.StatusReport.dictionary_sha256": "32",
            "obduck.ctl.ObjectManifest.sha256": "32",
            "obduck.ctl.DeviceInfo.dictionary_sha256": "32",
        }
        for pattern, size in expected.items():
            self.assertEqual(entries[pattern]["max_size"], size, pattern)

    def test_the_envelope_body_holds_the_largest_echo_and_no_more(self):
        # D-075: a 1024-byte EchoRequest is the largest message an envelope carries, so the
        # body bound is that message's encoded maximum - payload, its tag and two-byte length,
        # and the sequence's tag and five-byte varint - rounded up to an even size, which is
        # what lets nanopb enforce it exactly. The envelope then spans five ctl fragments.
        entries, _problems = check_proto_options.load_options(CONTROL_OPTIONS)
        body = int(entries["obduck.ctl.CtlEnvelope.body"]["max_size"])
        echo = int(entries["obduck.ctl.EchoRequest.payload"]["max_size"])
        self.assertEqual(echo, 1024)
        largest_echo = echo + 1 + 2 + 1 + 5
        self.assertEqual(body, largest_echo + largest_echo % 2)
        self.assertEqual(int(entries["obduck.ctl.EchoResponse.payload"]["max_size"]), echo)


class ProtoContentTests(unittest.TestCase):
    def setUp(self):
        self.text = support.read(CONTROL_PROTO)

    def test_the_mvp_command_set_is_complete(self):
        for command in (
            "GetStatusCommand",
            "SetStreamingCommand",
            "SelectTelemetryPlanCommand",
            "StartLogCommand",
            "StopLogCommand",
            "AddLogMarkerCommand",
            "GetLogStatusCommand",
        ):
            self.assertIn("message {0} {{".format(command), self.text)

    def test_commands_are_idempotent_by_construction(self):
        # rollout/MVP.md: use SetStreaming{enabled:true}, never ToggleStreaming.
        self.assertNotIn("message Toggle", self.text)
        self.assertIn("bool enabled = 1;", self.text)

    def test_the_envelope_carries_the_criticality_bit(self):
        self.assertIn("message CtlEnvelope {", self.text)
        self.assertIn("bool critical = 2;", self.text)

    def test_the_status_codes_match_the_usb_protocol_registry(self):
        for code, number in (
            ("STATUS_CODE_OK", 0),
            ("STATUS_CODE_INVALID_ARGUMENT", 1),
            ("STATUS_CODE_PERMISSION_DENIED", 4),
            ("STATUS_CODE_REQUEST_ID_CONFLICT", 9),
            ("STATUS_CODE_UNSUPPORTED_MAJOR", 10),
            ("STATUS_CODE_INTERNAL_ERROR", 11),
        ):
            self.assertIn("{0} = {1};".format(code, number), self.text)

    def test_can_modes_match_the_mode_ladder(self):
        for mode, number in (
            ("CAN_MODE_LISTEN_ONLY", 0),
            ("CAN_MODE_DIAGNOSTIC", 1),
            ("CAN_MODE_UNRESTRICTED", 2),
            ("CAN_MODE_PROGRAMMING", 3),
        ):
            self.assertIn("{0} = {1};".format(mode, number), self.text)

    def test_no_rt_frame_is_defined_here(self):
        # The RT encoding is the step-4 bench's decision. Defining a telemetry
        # frame now would pre-empt it.
        self.assertNotIn("TelemetryFrame", self.text)


# D-091: an enum field is the unsigned 32-bit value of its varint, and wider is malformed.
# nanopb makes that check only on its unsigned path: it generates an enum with no negative
# value as UENUM, which refuses a varint wider than the field, and an enum with one as ENUM,
# whose decoder casts to int32_t first and keeps the low bits of a ten-byte varint. A signed
# integer field takes that path too. These keep every enum of schema/ on the unsigned path.

PROTOS = ("control.proto", "usb.proto", "provisioning.proto", "display.proto", "admin.proto")
GENERATED_HEADERS = ("control.pb.h", "usb.pb.h", "provisioning.pb.h", "display.pb.h", "admin.pb.h")
SIGNED_TYPES = ("int32", "sint32", "sfixed32", "int64", "sint64", "sfixed64")


def negative_enum_values(text):
    """The `NAME = -n;` entries of every enum in a .proto text."""
    found, depth, in_enum = [], 0, False
    for line in text.splitlines():
        code = line.split("//")[0]
        if re.match(r"^\s*enum\s+\w+\s*\{", code):
            in_enum, depth = True, 0
        if in_enum:
            match = re.match(r"^\s*(\w+)\s*=\s*(-\s*\d+)\s*;", code)
            if match:
                found.append(match.group(1))
            depth += code.count("{") - code.count("}")
            if depth == 0 and "}" in code:
                in_enum = False
    return found


def signed_fields(text):
    """The fields of a .proto text declared with a signed integer type."""
    pattern = r"^\s*(?:repeated\s+)?({0})\s+(\w+)\s*=".format("|".join(SIGNED_TYPES))
    return [match.group(2) for match in re.finditer(pattern, text, re.M)]


class EnumWidthTests(unittest.TestCase):
    def test_every_schema_and_generated_header_is_guarded(self):
        # A schema left out of these lists is a schema whose enums nothing checks.
        protos = sorted(name for name in os.listdir(support.SCHEMA_DIR) if name.endswith(".proto"))
        self.assertEqual(sorted(PROTOS), protos)
        generated = os.path.join(support.SCHEMA_DIR, "generated")
        headers = sorted(name for name in os.listdir(generated) if name.endswith(".pb.h"))
        self.assertEqual(sorted(GENERATED_HEADERS), headers)

    def test_no_enum_declares_a_negative_value(self):
        for name in PROTOS:
            text = support.read(os.path.join(support.SCHEMA_DIR, name))
            self.assertEqual(negative_enum_values(text), [], name)
            self.assertEqual(signed_fields(text), [], name)

    def test_a_negative_enum_value_or_a_signed_field_is_found(self):
        text = support.read(os.path.join(support.SCHEMA_DIR, "usb.proto"))
        self.assertEqual(negative_enum_values(text.replace(
            "PROVISIONING_STATE_FAULTED = 4;",
            "PROVISIONING_STATE_FAULTED = 4;\n    PROVISIONING_STATE_BELOW = -1;")),
            ["PROVISIONING_STATE_BELOW"])
        self.assertEqual(signed_fields(text.replace(
            "uint32 project_revision = 10;", "int32 project_revision = 10;")),
            ["project_revision"])

    def test_nanopb_decodes_every_enum_field_unsigned(self):
        # The generated descriptors say UENUM wherever a field is an enum, and never ENUM.
        unsigned = 0
        for name in GENERATED_HEADERS:
            text = support.read(os.path.join(support.SCHEMA_DIR, "generated", name))
            self.assertNotRegex(text, r"X\(a,\s*\w+,\s*\w+,\s*ENUM,", name)
            unsigned += len(re.findall(r"X\(a,\s*\w+,\s*\w+,\s*UENUM,", text))
        self.assertGreaterEqual(unsigned, 21)


# D-097: schema/admin.proto must match docs/14's envelope field tables field for field. Vector
# classes 10 and 11 carry every body as protoc text beside the bytes their generator encoded by
# hand from those tables, so encoding the text with admin.proto proves the schema against them.
ADMIN_PROTO = os.path.join(support.SCHEMA_DIR, "admin.proto")
ENVELOPE_VECTORS = ("admin_envelope_v1.json", "management_envelope_v1.json")


def envelope_bodies():
    """Every protobuf body of classes 10 and 11: (where, message, protoc_text, body_hex)."""
    found = []
    for name in ENVELOPE_VECTORS:
        with open(os.path.join(support.VECTORS, name), "r", encoding="utf-8") as handle:
            document = json.load(handle)
        for envelope in document["envelopes"]:
            found.append((name + " " + envelope["name"], envelope["body"]))
        for key in ("roster_scenarios", "runtime_scenarios", "scenarios"):
            for scenario in document.get(key, []):
                for step in scenario["steps"]:
                    if "body" in step:
                        found.append((name + " " + scenario["name"] + "/" + step["step"], step["body"]))
    # A body that is deliberately not protobuf names no message of the schema.
    return [(where, body["message"], body["protoc_text"], body["body_hex"])
            for where, body in found if body["message"].startswith("obduck.")]


def protoc_encode(schema_dir, proto, message, text):
    completed = subprocess.run(
        ["protoc", "--proto_path=" + schema_dir, "--encode=" + message, os.path.join(schema_dir, proto)],
        input=text.encode("utf-8"), capture_output=True, check=False)
    if completed.returncode != 0:
        return None
    return completed.stdout.hex()


@unittest.skipIf(shutil.which("protoc") is None, "protoc is not installed")
class AdminProtoTests(unittest.TestCase):
    def mismatches(self, schema_dir):
        return [where for where, message, text, body_hex in envelope_bodies()
                if protoc_encode(schema_dir, "admin.proto", message, text) != body_hex]

    def test_every_envelope_body_encodes_from_its_protoc_text(self):
        bodies = envelope_bodies()
        self.assertGreaterEqual(len(bodies), 100)
        self.assertEqual(self.mismatches(support.SCHEMA_DIR), [])

    def test_a_renumbered_field_is_found(self):
        # The check above can fail: with one field number moved, bodies stop matching.
        with tempfile.TemporaryDirectory() as directory:
            shutil.copy(CONTROL_PROTO, os.path.join(directory, "control.proto"))
            text = support.read(ADMIN_PROTO)
            moved = text.replace("uint32 pending_revision = 6;", "uint32 pending_revision = 8;")
            self.assertNotEqual(moved, text)
            support.write(os.path.join(directory, "admin.proto"), moved)
            self.assertNotEqual(self.mismatches(directory), [])


if __name__ == "__main__":
    unittest.main()
