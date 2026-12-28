"""schema/testvectors/usb_object_exchanges_v1.json, the typed object transfer (D-094).

The endpoints that must pass this corpus are the two product-USB endpoints: the Gauge firmware
built as product_stack builds it, and the Console's object session (docs/17 section Required
vectors and failure tests, step 7b). This test is neither. It checks that the committed file
says what it claims: every payload and response re-encodes from its protoc text; every bundle's
length and digest recompute; every OK response carries exactly the fields its expectation lists;
status and detail codes are the registry's; and every scenario, replayed through a model of the
Gauge written here from docs/17 section "Object transfer and layout install", ends each step
where the file says it does. Bundle content is judged by test_display_v2_vector's validator,
which is written from docs/14's format 2 rules, not by the generator: a Gauge decodes display
bundle format 2 only (D-100).

It also runs the generator's --check, so the committed file is what the generator writes.
"""

import hashlib
import json
import os
import subprocess
import sys
import unittest

import support
import test_display_v2_vector as display
import test_exchange_vector as exchange

VECTOR = os.path.join(support.VECTORS, "usb_object_exchanges_v1.json")
AUTHORITY = os.path.join(support.VECTORS, "usb_authority_v1.json")
GENERATOR = os.path.join(support.TOOLS_DIR, "vectors", "gen_object_exchanges.py")

# D-094 appends three detail codes to the registry usb_authority_v1.json pins.
APPENDED_DETAILS = {"OBJECT_TYPE_UNSUPPORTED": 25, "NOT_PROVISIONED": 26,
                    "DISPLAY_UNAVAILABLE": 27}
TYPES = {"IdentifyGauge": 0x0023, "BeginObjectTransfer": 0x0060, "WriteObjectChunk": 0x0061,
         "GetObjectTransferStatus": 0x0062, "CommitObjectTransfer": 0x0063,
         "AbortObjectTransfer": 0x0064, "GetObjectStatus": 0x0065}
# docs/17: these four are refused HELLO_REQUIRED before Hello.
NEEDS_HELLO = ("BeginObjectTransfer", "WriteObjectChunk", "CommitObjectTransfer",
               "AbortObjectTransfer")

DISPLAY_BUNDLE = 3
GAUGE = 3
PROVISIONED, PENDING = 2, 3
NONE_OUTCOME, ACTIVE, FELL_BACK, REFUSED = 1, 2, 3, 4
MAX_IDENTIFY_MS = 30000
# D-100: the one display bundle format a Gauge decodes.
FORMAT = 2
# What the fixture Gauge's image draws: every GaugeStyle, ValueFont and DisplayUnit value
# display.proto lists, by name, as test_display_v2_vector's judge takes them.
IMAGE = {"gauge_styles": [display.STYLE_NAMES[number] for number in range(1, 8)],
         "value_fonts": [display.FONT_NAMES[number] for number in range(1, 20)],
         "display_units": [display.UNIT_NAMES[number] for number in range(0, 15)]}
# D-090 part 5: MVP firmware's per-connection cache holds the last four answers.
CACHE_ENTRIES = 4


def load(path):
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)


def protoc_encode(message, text):
    completed = subprocess.run(
        ["protoc", "--proto_path=" + support.SCHEMA_DIR, "--encode=" + message,
         os.path.join(support.SCHEMA_DIR, "usb.proto")],
        input=text.encode("utf-8"), capture_output=True, check=True)
    return completed.stdout.hex()


class Packed(list):
    """The values of one packed repeated scalar field, flattened after decoding."""


class Schema(exchange.Schema):
    """test_exchange_vector's reader, plus display.proto and packed repeated scalars, which
    protoc writes for supported_formats and DisplayObjectStatus's lists of enum values."""

    def __init__(self):
        exchange.Schema.__init__(self)
        self._parse(support.read(os.path.join(support.SCHEMA_DIR, "display.proto")))

    def _value(self, message, name, spec, wire, raw, bounded):
        if spec["repeated"] and wire == 2 and (spec["type"] == "uint32" or
                                               spec["type"] in self.enums):
            values, position = Packed(), 0
            while position < len(raw):
                value, position = exchange.varint(raw, position)
                values.append(value)
            return values
        return exchange.Schema._value(self, message, name, spec, wire, raw, bounded)

    def decode(self, message, data, bounded=True):
        out = exchange.Schema.decode(self, message, data, bounded)
        for key, value in out.items():
            if isinstance(value, list):
                flat = []
                for item in value:
                    flat.extend(item if isinstance(item, Packed) else [item])
                out[key] = flat
        return out


def make_schema():
    return Schema()


def stripped(value):
    """A message with default scalars and absent submessages removed; a present submessage
    stays, even empty."""
    if isinstance(value, dict):
        out = {}
        for key, item in value.items():
            if item is None or item is False or item == 0 or item == "" or item == []:
                if not isinstance(item, dict):
                    continue
            out[key] = stripped(item)
        return out
    if isinstance(value, list):
        return [stripped(item) for item in value]
    return value


class Answer:
    def __init__(self, status, detail, fields=None, human=None):
        self.status = status
        self.detail = detail
        self.fields = fields or {}
        self.human = human


class Gauge:
    """One device, from docs/17 § Object transfer and layout install and D-094's boot rules.
    Persistent: two display slots and object staging. Per boot: the slot in use and the boot
    outcome. Per connection: whether Hello was answered."""

    def __init__(self, fixture, overrides, statuses, details):
        self.device = dict(fixture["device"])
        self.device.update(overrides)
        self.s = statuses
        self.d = details
        self.slots = [None, None]       # {"seq": n, "data": bytes}
        self.staging = None
        self.fail_store = False
        self.boot()

    # Lifecycle --------------------------------------------------------------------------

    def judge(self, data, stage):
        target = {"device_id_hex": self.device["device_id_hex"],
                  "hardware": self.device["hardware"], "panel": self.device["panel"]}
        try:
            return display.judge(data, stage, target, self.device["dictionary_sha256_hex"],
                                 self.signals, IMAGE), None
        except display.Refused as refusal:
            return None, refusal

    def acceptable(self, index):
        slot = self.slots[index]
        return slot is not None and self.judge(slot["data"], "boot")[0] is not None

    def boot(self):
        self.hello_done = False
        self.cache = []
        self.last_chunk = None
        stored = sorted((i for i in (0, 1) if self.slots[i] is not None),
                        key=lambda i: -self.slots[i]["seq"])
        self.in_use, self.outcome, self.boot_detail = None, NONE_OUTCOME, ""
        if self.device["provisioning_state"] not in (PROVISIONED, PENDING) or not stored:
            return
        # docs/17: a slot holding another Gauge's bundle is ignored, so it is never the refused
        # newest slot. With only such slots nothing is stored for this device: NONE, with
        # boot_detail naming the rule that set the first aside.
        refused_rule, foreign_rule = None, None
        for index in stored:
            verdict, refusal = self.judge(self.slots[index]["data"], "boot")
            if verdict is not None:
                self.in_use = index
                self.outcome = ACTIVE if refused_rule is None else FELL_BACK
                self.boot_detail = refused_rule or ""
                return
            if refusal.rule == "DEVICE_MISMATCH":
                foreign_rule = foreign_rule or refusal.rule
            elif refused_rule is None:
                refused_rule = refusal.rule
        if refused_rule is not None:
            self.outcome, self.boot_detail = REFUSED, refused_rule
        else:
            self.boot_detail = foreign_rule

    def reconnect(self):
        self.hello_done = False
        self.cache = []

    def active(self):
        return None if self.in_use is None else self.slots[self.in_use]["data"]

    def previous(self):
        if self.in_use is None:
            return None
        other = 1 - self.in_use
        return self.slots[other]["data"] if self.acceptable(other) else None

    def state(self):
        def digest(data):
            return "" if data is None else hashlib.sha256(data).hexdigest()
        staged = None
        if self.staging is not None:
            staged = {"transaction_id_hex": self.staging["tid"],
                      "next_offset": self.staging["next"]}
        return {"active_sha256_hex": digest(self.active()),
                "previous_sha256_hex": digest(self.previous()), "staged": staged}

    # Answers ----------------------------------------------------------------------------

    def refuse(self, status, detail, human=None):
        return Answer(self.s[status], self.d.get(detail, APPENDED_DETAILS.get(detail)),
                      human=human)

    def ok(self, fields):
        return Answer(0, 0, fields)

    def handle(self, type_name, request, request_id, payload_hex):
        # The dispatcher's refusals come first and are never recorded (D-090 part 5).
        if self.device["kind"] != GAUGE:
            return self.refuse("UNSUPPORTED", "NOT_IMPLEMENTED_IN_THIS_BUILD")
        if type_name in NEEDS_HELLO and not self.hello_done:
            return self.refuse("WRONG_STATE", "HELLO_REQUIRED")
        cached = type_name in NEEDS_HELLO
        if cached:
            for entry_id, entry_type, entry_payload, answer in self.cache:
                if entry_id != request_id:
                    continue
                if (entry_type, entry_payload) == (type_name, payload_hex):
                    return answer
                # A conflict is answered and leaves the entry in place.
                return self.refuse("REQUEST_ID_CONFLICT", "NONE")
        if request is None:
            answer = self.refuse("INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        else:
            answer = getattr(self, "on_" + type_name)(request)
        if cached:
            # Every answer a handler gave, refusals included; the oldest goes first.
            self.cache = (self.cache + [(request_id, type_name, payload_hex, answer)])[
                -CACHE_ENTRIES:]
        return answer

    def on_IdentifyGauge(self, request):
        if self.device["panel"] == 0:
            return self.refuse("WRONG_STATE", "DISPLAY_UNAVAILABLE")
        return self.ok({"duration_ms": min(request.get("duration_ms", 0), MAX_IDENTIFY_MS)})

    def on_BeginObjectTransfer(self, request):
        tid = request.get("transaction_id_hex", "")
        manifest = request.get("manifest")
        if (len(tid) != 32 or manifest is None or len(manifest.get("sha256_hex", "")) != 64 or
                manifest.get("object_id_hex", "") != manifest.get("sha256_hex", "") or
                len(manifest.get("target_device_id_hex", "")) != 32):
            return self.refuse("INVALID_ARGUMENT", "INVALID_IDENTIFIER")
        if self.device["provisioning_state"] not in (PROVISIONED, PENDING):
            return self.refuse("WRONG_STATE", "NOT_PROVISIONED")
        if manifest.get("object_type", 0) != DISPLAY_BUNDLE:
            return self.refuse("UNSUPPORTED", "OBJECT_TYPE_UNSUPPORTED")
        if manifest.get("format_version", 0) not in self.device["supported_formats"]:
            return self.refuse("UNSUPPORTED", "UNSUPPORTED_BUNDLE_FORMAT")
        if (manifest["target_device_id_hex"] != self.device["device_id_hex"] or
                manifest.get("target_hw", "") != self.device["hardware"]):
            return self.refuse("INVALID_ARGUMENT", "WRONG_TARGET")
        if self.device["panel"] == 0:
            return self.refuse("WRONG_STATE", "DISPLAY_UNAVAILABLE")
        encoded = manifest.get("encoded_size", 0)
        # D-090: a manifest declaring no bytes is malformed, not too large.
        if encoded == 0:
            return self.refuse("INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        if encoded > self.device["max_encoded_bytes"]:
            return self.refuse("OUT_OF_SPACE", "BUNDLE_TOO_LARGE")
        if manifest.get("decoded_size_limit", 0) != encoded:
            return self.refuse("INVALID_ARGUMENT", "DECLARED_SIZE_MISMATCH")
        answer = {"transaction_id_hex": tid, "max_chunk_bytes": self.device["max_chunk_bytes"]}
        if self.staging is not None:
            if self.staging["tid"] == tid and self.staging["manifest"] == manifest:
                answer.update({"next_offset": self.staging["next"], "resumed": True})
                return self.ok(answer)
            return self.refuse("BUSY", "TRANSACTION_BUSY")
        self.staging = {"tid": tid, "manifest": manifest, "data": bytearray(encoded),
                        "next": 0}
        self.last_chunk = None
        answer.update({"next_offset": 0, "resumed": False})
        return self.ok(answer)

    def on_WriteObjectChunk(self, request):
        # D-090, provisioning's rows C1 to C3: nothing staged is NOT_FOUND, as a commit answers
        # it, and only then is the identifier's length read.
        if self.staging is None:
            return self.refuse("NOT_FOUND", "NO_TRANSACTION")
        if len(request.get("transaction_id_hex", "")) != 32:
            return self.refuse("INVALID_ARGUMENT", "INVALID_IDENTIFIER")
        if request.get("transaction_id_hex", "") != self.staging["tid"]:
            return self.refuse("NOT_FOUND", "TRANSACTION_MISMATCH")
        chunk = bytes.fromhex(request.get("data_hex", ""))
        offset = request.get("offset", 0)
        if not chunk or len(chunk) > self.device["max_chunk_bytes"]:
            return self.refuse("INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        staged = self.staging
        if offset == staged["next"]:
            if offset + len(chunk) > staged["manifest"]["encoded_size"]:
                return self.refuse("INVALID_ARGUMENT", "DECLARED_SIZE_MISMATCH")
            staged["data"][offset:offset + len(chunk)] = chunk
            staged["next"] = offset + len(chunk)
            self.last_chunk = (offset, chunk)
            return self.ok({"next_offset": staged["next"], "duplicate_accepted": False})
        if self.last_chunk is not None and offset == self.last_chunk[0]:
            if chunk != self.last_chunk[1]:
                return self.refuse("INTEGRITY_FAILED", "OVERLAP_CONFLICT")
            return self.ok({"next_offset": staged["next"], "duplicate_accepted": True})
        return self.refuse("INVALID_ARGUMENT", "NON_CONTIGUOUS_CHUNK")

    def on_GetObjectTransferStatus(self, request):
        if self.staging is None:
            return self.ok({"transaction_active": False})
        manifest = self.staging["manifest"]
        return self.ok({"transaction_active": True, "transaction_id_hex": self.staging["tid"],
                        "object_type": manifest["object_type"],
                        "manifest_sha256_hex": manifest["sha256_hex"],
                        "next_offset": self.staging["next"],
                        "declared_size": manifest["encoded_size"]})

    def committed(self, already):
        return self.ok({"object_type": DISPLAY_BUNDLE,
                        "active_sha256_hex": hashlib.sha256(self.active()).hexdigest(),
                        "reboot_required": not already, "already_active": already})

    def on_CommitObjectTransfer(self, request):
        sha = request.get("sha256_hex", "")
        size = request.get("encoded_size", 0)
        active = self.active()
        # D-090 row K1: the identifier first, wherever it appears.
        if len(request.get("transaction_id_hex", "")) != 32:
            return self.refuse("INVALID_ARGUMENT", "INVALID_IDENTIFIER")
        if self.staging is None:
            if (active is not None and sha == hashlib.sha256(active).hexdigest() and
                    size == len(active)):
                return self.committed(True)
            return self.refuse("NOT_FOUND", "NO_TRANSACTION")
        staged = self.staging
        manifest = staged["manifest"]
        if request.get("transaction_id_hex", "") != staged["tid"]:
            return self.refuse("NOT_FOUND", "TRANSACTION_MISMATCH")
        # D-090: another size before completeness, which would send the Console to resume.
        if size != manifest["encoded_size"]:
            return self.refuse("INVALID_ARGUMENT", "DECLARED_SIZE_MISMATCH")
        if staged["next"] != manifest["encoded_size"]:
            return self.refuse("WRONG_STATE", "INCOMPLETE_BUNDLE")
        if sha != manifest["sha256_hex"]:
            return self.refuse("INVALID_ARGUMENT", "DIGEST_MISMATCH")
        # docs/17's order from here: the staged SHA-256, then the activator, which refuses on
        # the device's state before it reads the bytes and keeps staging (D-085), except that
        # the active object's bytes again need no panel. Every other refusal drops staging.
        data = bytes(staged["data"])
        if hashlib.sha256(data).hexdigest() != manifest["sha256_hex"]:
            self.staging = None
            return self.refuse("INTEGRITY_FAILED", "DIGEST_MISMATCH", "STAGED_BYTES_MISMATCH")
        if self.device["provisioning_state"] not in (PROVISIONED, PENDING):
            return self.refuse("WRONG_STATE", "NOT_PROVISIONED")
        if active is not None and data == active:
            self.staging = None
            return self.committed(True)
        if self.device["panel"] == 0:
            return self.refuse("WRONG_STATE", "DISPLAY_UNAVAILABLE")
        self.staging = None
        _, refusal = self.judge(data, "install")
        if refusal is not None:
            status, detail = display.COMMIT.get(refusal.rule,
                                                ("INVALID_ARGUMENT", "BUNDLE_CONTENT_INVALID"))
            return self.refuse(status, detail, refusal.rule)
        if self.fail_store:
            self.fail_store = False
            return self.refuse("INTERNAL_ERROR", "CONFIGURATION_STORE_FAILED")
        # The slot not in use, never the one on screen (D-094's trap after a fallback).
        if self.in_use is not None:
            target = 1 - self.in_use
        elif None in self.slots:
            target = self.slots.index(None)
        else:
            target = min((0, 1), key=lambda i: self.slots[i]["seq"])
        sequence = max([slot["seq"] for slot in self.slots if slot is not None] + [0]) + 1
        self.slots[target] = {"seq": sequence, "data": data}
        self.in_use = target
        return self.committed(False)

    def on_AbortObjectTransfer(self, request):
        if len(request.get("transaction_id_hex", "")) != 32:
            return self.refuse("INVALID_ARGUMENT", "INVALID_IDENTIFIER")
        if self.staging is not None and request.get("transaction_id_hex", "") == self.staging["tid"]:
            self.staging = None
            return self.ok({"staging_cleared": True})
        return self.ok({"staging_cleared": False})

    def on_GetObjectStatus(self, request):
        if request.get("object_type", 0) != DISPLAY_BUNDLE:
            return self.refuse("UNSUPPORTED", "OBJECT_TYPE_UNSUPPORTED")

        def stored(data):
            if data is None:
                return None
            return {"sha256_hex": hashlib.sha256(data).hexdigest(), "encoded_size": len(data),
                    "format_version": FORMAT}
        active = self.active()
        current = False
        if active is not None:
            bundle = display.decode("DisplayBundleV2", active)
            current = bundle["dictionary_sha256"].hex() == self.device["dictionary_sha256_hex"]
        pending = "" if self.staging is None else self.staging["tid"]
        # docs/17 § At boot: FACTORY and FAULTED render nothing, NONE without the built-in
        # layout, which only a configured Gauge with no acceptable bundle shows.
        configured = self.device["provisioning_state"] in (PROVISIONED, PENDING)
        return self.ok({
            "object_type": DISPLAY_BUNDLE,
            "supported_formats": list(self.device["supported_formats"]),
            "max_encoded_bytes": self.device["max_encoded_bytes"],
            "active": stored(active),
            "previous": stored(self.previous()),
            "boot_outcome": self.outcome,
            "boot_detail": self.boot_detail,
            "display": {"display_profile": self.device["panel"], "dictionary_current": current,
                        "built_in_layout": configured and self.in_use is None,
                        "supported": {"gauge_styles": list(self.device["gauge_styles"]),
                                      "value_fonts": list(self.device["value_fonts"]),
                                      "display_units": list(self.device["display_units"])}},
            "pending_transaction_id_hex": pending,
        })


class ObjectExchangeVectorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.vector = load(VECTOR)
        authority = load(AUTHORITY)
        cls.statuses = authority["status_codes"]
        cls.details = dict(authority["detail_codes"])
        cls.schema = make_schema()
        cls.signals = display.parse_dictionary(cls.vector["fixture"]["dictionary"]["canonical_text"])

    def gauge(self, overrides):
        device = Gauge(self.vector["fixture"], overrides, self.statuses, self.details)
        device.signals = self.signals
        device.boot()
        return device

    def requests(self):
        for scenario in self.vector["scenarios"]:
            for step in scenario["steps"]:
                if step["op"] == "request":
                    yield scenario, step

    def test_the_generator_writes_the_committed_file(self):
        completed = subprocess.run([sys.executable, GENERATOR, "--check"],
                                   capture_output=True, text=True, check=False)
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def test_the_appended_detail_codes_follow_the_registry(self):
        for name, value in APPENDED_DETAILS.items():
            if name in self.details:
                self.assertEqual(self.details[name], value, name)
        # Codes 28 to 39 are V1's (D-097, D-098), appended after these.
        known = [value for name, value in self.details.items() if name not in APPENDED_DETAILS and value < 28]
        self.assertEqual(max(known), 24)

    def test_every_bundle_recomputes(self):
        for name, bundle in self.vector["bundles"].items():
            data = bytes.fromhex(bundle["hex"])
            completed = subprocess.run(
                ["protoc", "--proto_path=" + support.SCHEMA_DIR,
                 "--encode=obduck.display.DisplayBundleV2",
                 os.path.join(support.SCHEMA_DIR, "display.proto")],
                input=bundle["protoc_text"].encode("utf-8"), capture_output=True, check=True)
            self.assertEqual(completed.stdout, data, name)
            self.assertEqual(len(data), bundle["encoded_size"], name)
            self.assertEqual(hashlib.sha256(data).hexdigest(), bundle["sha256_hex"], name)

    def test_every_payload_and_response_reencodes(self):
        for scenario, step in self.requests():
            label = scenario["name"] + "/" + step["name"]
            request = step["request"]
            if "payload_note" not in request:
                self.assertEqual(protoc_encode(request["message"], request["protoc_text"]),
                                 request["payload_hex"], label)
            response = step["response"]
            self.assertEqual(protoc_encode(response["message"], response["protoc_text"]),
                             response["hex"], label)

    def test_codes_and_types_are_the_registrys(self):
        for scenario, step in self.requests():
            label = scenario["name"] + "/" + step["name"]
            expect = step["expect"]
            self.assertEqual(TYPES[step["type_name"]], step["message_type"], label)
            self.assertEqual(self.statuses[expect["status_name"]], expect["status"], label)
            name = expect["detail_name"]
            self.assertEqual(self.details.get(name, APPENDED_DETAILS.get(name)),
                             expect["detail_code"], label)

    def test_every_response_carries_what_its_expectation_says(self):
        for scenario, step in self.requests():
            label = scenario["name"] + "/" + step["name"]
            message = step["response"]["message"]
            decoded = self.schema.decode(message, bytes.fromhex(step["response"]["hex"]))
            status = decoded.pop("status", {})
            expect = step["expect"]
            self.assertEqual(status.get("status", 0), expect["status"], label)
            self.assertEqual(status.get("detail_code", 0), expect["detail_code"], label)
            if "human_detail_starts_with" in expect:
                self.assertTrue(status.get("human_detail", "").startswith(
                    expect["human_detail_starts_with"]), label)
            self.assertEqual(stripped(decoded), stripped(expect["fields"]), label)
            if expect["status"] != 0:
                self.assertEqual(decoded, {}, label + ": a refusal is the preamble alone")

    def test_every_scenario_replays_through_the_model(self):
        for scenario in self.vector["scenarios"]:
            device = self.gauge(scenario["device"])
            for step in scenario["steps"]:
                op = step["op"]
                label = "{0}/{1}".format(scenario["name"], step.get("name", op))
                if op == "hello":
                    device.hello_done = True
                    continue
                if op == "reconnect":
                    device.reconnect()
                elif op == "reboot":
                    # how_to_run: a reboot's `device` changes those properties from here on.
                    device.device.update(step.get("device", {}))
                    device.boot()
                elif op == "corrupt_staged_byte":
                    device.staging["data"][step["offset"]] ^= 0xFF
                elif op == "fail_next_store_write":
                    device.fail_store = True
                elif op == "replace_slot":
                    stored = [i for i in (0, 1) if device.slots[i] is not None]
                    newest = max(stored, key=lambda i: device.slots[i]["seq"])
                    device.slots[newest]["data"] = bytes.fromhex(
                        self.vector["bundles"][step["bundle"]]["hex"])
                elif op == "request":
                    request = step["request"]
                    try:
                        decoded = self.schema.decode(request["message"],
                                                     bytes.fromhex(request["payload_hex"]))
                    except exchange.DecodeError:
                        decoded = None
                    answer = device.handle(step["type_name"], decoded, step["request_id"],
                                           request["payload_hex"])
                    expect = step["expect"]
                    self.assertEqual((answer.status, answer.detail),
                                     (expect["status"], expect["detail_code"]), label)
                    self.assertEqual(stripped(answer.fields), stripped(expect["fields"]), label)
                    if "human_detail_starts_with" in expect:
                        self.assertEqual(answer.human, expect["human_detail_starts_with"], label)
                else:
                    self.fail("{0}: unknown op".format(label))
                if op == "replace_slot":
                    # The running Gauge still shows what it loaded; only the next boot reads it.
                    self.assertNotIn("state_after", step, label)
                    continue
                state_after = step["expect"]["state_after"] if op == "request" else step["state_after"]
                self.assertEqual(device.state(), state_after, label + " state")

    def test_the_scenarios_cover_d094(self):
        items = {scenario["item"] for scenario in self.vector["scenarios"]}
        self.assertEqual(items, set(range(1, 13)))
        details = {step["expect"]["detail_name"] for _, step in self.requests()}
        for name in ("OBJECT_TYPE_UNSUPPORTED", "NOT_PROVISIONED", "DISPLAY_UNAVAILABLE",
                     "TRANSACTION_BUSY", "BUNDLE_TOO_LARGE", "DECLARED_SIZE_MISMATCH",
                     "OVERLAP_CONFLICT", "NON_CONTIGUOUS_CHUNK", "INCOMPLETE_BUNDLE",
                     "DIGEST_MISMATCH", "BUNDLE_CONTENT_INVALID", "DICTIONARY_MISMATCH",
                     "WRONG_TARGET", "CONFIGURATION_STORE_FAILED", "NOT_IMPLEMENTED_IN_THIS_BUILD",
                     "HELLO_REQUIRED"):
            self.assertIn(name, details)
        chunked = [step for scenario in self.vector["scenarios"]
                   if scenario["device"].get("max_chunk_bytes") == 512
                   for step in scenario["steps"]
                   if step.get("type_name") == "WriteObjectChunk" and step["expect"]["status"] == 0]
        self.assertTrue(chunked)
        for step in chunked:
            self.assertLessEqual(len(step["request"]["payload_hex"]) // 2, 512 + 32)


if __name__ == "__main__":
    unittest.main()
