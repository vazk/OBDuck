"""schema/testvectors/usb_exchanges_v1.json, G2 items 4 to 6 (docs/17; D-064, D-068, D-081, D-082).

The endpoints that must pass this corpus are the two product-USB endpoints, the firmware dispatcher
and the Console (docs/17 section Required vectors and failure tests; D-051). This test is neither.
It checks that the committed file says what it claims: every payload, played response and bundle
re-encodes from its protoc text; every digest and length recomputes from the bytes; every request's
fields are what its payload carries; status, detail and type names agree with the registries in
usb_authority_v1.json; and every scenario, replayed through a model of the device written here from
docs/17, ends each step where the file says it does. The model raises NotFixed wherever docs/17
leaves an outcome open, so a step that depends on such an outcome cannot enter the corpus.
"""

import copy
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import unittest

import support

VECTOR = os.path.join(support.VECTORS, "usb_exchanges_v1.json")
AUTHORITY = os.path.join(support.VECTORS, "usb_authority_v1.json")
PROTOS = ("usb.proto", "control.proto", "provisioning.proto")
OPTIONS = ("usb.options", "control.options", "provisioning.options")

ROLES = ("sends", "may_send", "retry", "must_not_send", "runner_built", "setup")
OPS = ("request", "event", "reconnect", "reboot", "reconnect_after_commit")
CANONICAL_HEADER = b"obduck/sigdict-canonical/v1\n"


def load(path):
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)


def protoc_encode(message, proto, text):
    completed = subprocess.run(
        ["protoc", "--proto_path=" + support.SCHEMA_DIR, "--encode=" + message,
         os.path.join(support.SCHEMA_DIR, proto)],
        input=text.encode("utf-8"), capture_output=True, check=True)
    return completed.stdout.hex()


# ---------------------------------------------------------------------------------------------
# A small bounded protobuf reader, so the test can look inside the bytes without a protobuf
# runtime. Field numbers and types come from the .proto files, bounds from the .options files.
# ---------------------------------------------------------------------------------------------

SCALARS = {"uint32", "uint64", "int32", "int64", "bool", "string", "bytes", "float", "double",
           "fixed32", "fixed64", "sfixed32", "sfixed64", "sint32", "sint64"}


class DecodeError(Exception):
    pass


class Schema:
    def __init__(self):
        self.messages = {}
        self.enums = set()
        self.bounds = {}
        for name in PROTOS:
            self._parse(support.read(os.path.join(support.SCHEMA_DIR, name)))
        for name in OPTIONS:
            for line in support.read(os.path.join(support.SCHEMA_DIR, name)).splitlines():
                match = re.match(r"^(obduck\.\w+\.\w+)\.(\w+)\s+max_(size|count):(\d+)", line)
                if match:
                    self.bounds[(match.group(1), match.group(2))] = (match.group(3),
                                                                     int(match.group(4)))

    def _parse(self, text):
        package = re.search(r"^package\s+([\w.]+);", text, re.M).group(1)
        current, depth = None, 0
        for line in text.splitlines():
            line = line.split("//")[0]
            opened = re.match(r"^\s*(message|enum)\s+(\w+)\s*\{", line)
            if depth == 0 and opened:
                qualified = package + "." + opened.group(2)
                if opened.group(1) == "enum":
                    self.enums.add(qualified)
                    current = None
                else:
                    current = qualified
                    self.messages[current] = {}
            elif current is not None and depth >= 1:
                field = re.match(r"^\s*(repeated\s+)?([\w.]+)\s+(\w+)\s*=\s*(\d+)\s*;", line)
                if field:
                    kind = field.group(2)
                    if kind not in SCALARS and "." not in kind:
                        kind = package + "." + kind
                    self.messages[current][field.group(3)] = {
                        "number": int(field.group(4)), "type": kind,
                        "repeated": bool(field.group(1))}
            depth += line.count("{") - line.count("}")
            if depth == 0:
                current = None

    def field(self, message, name):
        base = name[:-4] if name.endswith("_hex") else name
        spec = self.messages[message].get(base)
        if spec is None:
            raise KeyError("{0} has no field {1}".format(message, name))
        if name.endswith("_hex") != (spec["type"] == "bytes"):
            raise KeyError("{0}.{1}: _hex is for bytes fields only".format(message, name))
        return base, spec

    def default(self, spec):
        kind = spec["type"]
        if spec["repeated"]:
            return []
        if kind == "bool":
            return False
        if kind in ("string", "bytes"):
            return ""
        if kind in ("float", "double"):
            return 0.0
        if kind in self.messages:
            return {}
        return 0

    def decode(self, message, data, bounded=True):
        specs = {spec["number"]: (name, spec) for name, spec in self.messages[message].items()}
        out = {}
        position = 0
        while position < len(data):
            key, position = varint(data, position)
            number, wire = key >> 3, key & 7
            if number == 0:
                raise DecodeError("field number 0")
            if wire == 0:
                raw, position = varint(data, position)
            elif wire == 1:
                raw, position = take(data, position, 8)
            elif wire == 2:
                length, position = varint(data, position)
                raw, position = take(data, position, length)
            elif wire == 5:
                raw, position = take(data, position, 4)
            else:
                raise DecodeError("wire type {0}".format(wire))
            if number not in specs:
                continue
            name, spec = specs[number]
            value = self._value(message, name, spec, wire, raw, bounded)
            key_name = name + "_hex" if spec["type"] == "bytes" else name
            if spec["repeated"]:
                out.setdefault(key_name, []).append(value)
            else:
                out[key_name] = value
        for name, spec in self.messages[message].items():
            bound = self.bounds.get((message, name)) if bounded else None
            if bound and bound[0] == "count" and len(out.get(name, [])) > bound[1]:
                raise DecodeError("{0}.{1}: more than {2}".format(message, name, bound[1]))
        return out

    def _value(self, message, name, spec, wire, raw, bounded):
        kind = spec["type"]
        bound = self.bounds.get((message, name)) if bounded else None
        if kind in ("bytes", "string"):
            if wire != 2:
                raise DecodeError("wire type for " + name)
            limit = None if bound is None else (bound[1] if kind == "bytes" else bound[1] - 1)
            if limit is not None and len(raw) > limit:
                raise DecodeError("{0}.{1}: {2} bytes".format(message, name, len(raw)))
            return raw.hex() if kind == "bytes" else raw.decode("utf-8")
        if kind in self.messages:
            if wire != 2:
                raise DecodeError("wire type for " + name)
            return self.decode(kind, raw, bounded)
        if kind == "float":
            if wire != 5:
                raise DecodeError("wire type for " + name)
            return struct.unpack("<f", raw)[0]
        if wire != 0:
            raise DecodeError("wire type for " + name)
        if kind in ("uint32", "int32") or kind in self.enums:
            if raw >= 1 << 32:
                raise DecodeError(name + " beyond 32 bits")
        if kind == "bool":
            return bool(raw)
        return raw


def varint(data, position):
    value, shift = 0, 0
    while True:
        if position >= len(data):
            raise DecodeError("truncated varint")
        byte = data[position]
        position += 1
        value |= (byte & 0x7f) << shift
        if not byte & 0x80:
            break
        shift += 7
        if shift >= 70:
            raise DecodeError("varint too long")
    if value >= 1 << 64:
        raise DecodeError("varint beyond 64 bits")
    return value, position


def take(data, position, length):
    if position + length > len(data):
        raise DecodeError("length runs past the end")
    return data[position:position + length], position + length


# ---------------------------------------------------------------------------------------------
# The device, from docs/17
# ---------------------------------------------------------------------------------------------

class NotFixed(Exception):
    """docs/17 does not fix this outcome, so the corpus must not depend on it."""


PROVISIONED, PENDING = 2, 3
# D-082: every state-changing request but ExecuteCommand uses the per-connection cache; that is
# the provisioning transaction's mutations and the telemetry subscription.
CACHED = ("BeginProvision", "WriteProvisionChunk", "CommitProvision", "AbortProvision",
          "SubscribeTelemetry", "UnsubscribeTelemetry")
MAX_CHUNK = 1024


class Device:
    """One target Hub. Persistent: active slot and staging. Per boot/connection: the rest."""

    def __init__(self, fixture, bundles, schema, codes, details, registry):
        self.fixture = fixture
        self.target = fixture["target"]
        self.schema = schema
        self.codes = codes
        self.details = details
        self.registry = registry
        start = bundles[fixture["active_at_start"]["bundle"]]
        self.active = {"revision": start["project_revision"], "transaction": None,
                       "sha256": start["sha256_hex"], "length": start["length"],
                       "dictionary": fixture["dictionary"]["sha256_hex"]}
        self.staging = None
        self.connection_ended()

    # Lifecycle ---------------------------------------------------------------------------

    def connection_ended(self):
        self.hello_done = False
        self.subscribed = False          # R2: the Console resubscribes after reconnect
        self.subscription_dictionary = None
        self.recorded = {}               # request ID -> (type, payload, answer, step name)
        self.latest = None               # the one result a bounded cache surely still holds

    def lifecycle(self, op):
        # Staging and the active slot survive a reboot (docs/17: no clock-based expiry; power
        # loss before commit leaves the previous configuration active). Everything else is per
        # connection, and a reboot also ends the connection.
        self.connection_ended()

    def state(self):
        staging = None
        if self.staging is not None:
            staging = {"transaction_id_hex": self.staging["transaction"],
                       "next_offset": len(self.staging["bytes"])}
        return {"active_project_revision": self.active["revision"], "staging": staging,
                "subscribed": self.subscribed}

    # Answers -----------------------------------------------------------------------------

    def ok(self, fields):
        return {"outcome": "ok", "status": 0, "status_name": "OK", "fields": fields}

    def refused(self, status=None, detail=None, fields=None):
        answer = {"outcome": "refused"}
        open_items = []
        if status is None:
            open_items.append("status")
        else:
            answer["status"], answer["status_name"] = self.codes[status], status
        if detail is None:
            open_items.append("detail_code")
        else:
            answer["detail_code"], answer["detail_name"] = self.details[detail], detail
        if fields:
            answer["fields"] = fields
        if open_items:
            answer["not_fixed"] = open_items
        return answer

    def pending_hex(self):
        return "" if self.staging is None else self.staging["transaction"]

    def provisioning_state(self):
        # This target is never factory-fresh in the corpus: it always holds an active project.
        return PENDING if self.staging is not None else PROVISIONED

    # Dispatch ----------------------------------------------------------------------------

    def request(self, step, payload):
        header = step["header"]
        type_name = step["type_name"]
        supported = self.target["supported"]
        if not supported["min_major"] <= header["major"] <= supported["max_major"]:
            if type_name == "Hello":
                return self.refused("UNSUPPORTED_MAJOR", None, {"supported": dict(supported)})
            return {"response": "none"}
        if type_name != "Hello" and not self.hello_done:
            raise NotFixed("a request before Hello: only ExecuteCommand's answer is specified")
        if step["message_type"] not in self.registry:
            return self.refused("UNSUPPORTED")
        if type_name == "Hello":
            self.hello_done = True
            return self.ok(self.hello_fields())
        if type_name == "GetStatus":
            return self.ok(self.status_fields())
        if type_name == "GetProvisionStatus":
            return self.provision_status(payload)
        if type_name not in CACHED:
            raise NotFixed(type_name)

        request_id = step["request_id"]
        prior = self.recorded.get(request_id)
        if prior is not None:
            prior_type, prior_payload, prior_answer, prior_name = prior
            if prior_type != type_name:
                raise NotFixed("a request ID reused under another message type")
            if prior_answer.get("outcome") != "ok":
                raise NotFixed("whether the cache records a refusal")
            if self.latest != request_id:
                raise NotFixed("whether a bounded cache of unstated size still holds it")
            if prior_payload != step["request"]["payload_hex"]:
                return self.refused("REQUEST_ID_CONFLICT")
            # The cache MAY answer; a miss executes again, which changes nothing (D-064).
            shadow = copy.deepcopy(self)
            executed = shadow.execute(type_name, payload)
            if shadow.state() != self.state():
                raise AssertionError("a retry that executes again changed state")
            return {"any_of": [{"same_response_as": prior_name}, executed]}
        answer = self.execute(type_name, payload)
        self.recorded[request_id] = (type_name, step["request"]["payload_hex"], answer,
                                     step["name"])
        self.latest = request_id
        return answer

    def execute(self, type_name, payload):
        return {
            "BeginProvision": self.begin,
            "WriteProvisionChunk": self.write,
            "CommitProvision": self.commit,
            "AbortProvision": self.abort,
            "SubscribeTelemetry": self.subscribe,
            "UnsubscribeTelemetry": self.unsubscribe,
        }[type_name](payload)

    # Discovery ---------------------------------------------------------------------------

    def hello_fields(self):
        target = self.target
        return {
            "device_kind": target["device_kind"],
            "supported": dict(target["supported"]),
            "provisioning_state": self.provisioning_state(),
            "factory_wifi_mac_hex": target["factory_wifi_mac_hex"],
            "device_id_hex": target["device_id_hex"],
            "project_id_hex": self.fixture["active_at_start"]["project_id_hex"],
            "project_revision": self.active["revision"],
            "limits": dict(target["limits"]),
            "pending_transaction_id_hex": self.pending_hex(),
        }

    def status_fields(self):
        return {
            "report": {
                "project_id_hex": self.fixture["active_at_start"]["project_id_hex"],
                "project_revision": self.active["revision"],
                "can_mode": 0,
                "logging": False,
                "dictionary_sha256_hex": self.active["dictionary"],
            },
            "telemetry_subscription_active": self.subscribed,
            "log_read_session_active": False,
            "provisioning_state": self.provisioning_state(),
            "pending_transaction_id_hex": self.pending_hex(),
        }

    # The transaction, docs/17 section Transaction sequence ---------------------------------

    def manifest_refusal(self, manifest):
        failures = []
        if manifest.get("bundle_format_version", 0) != 1:
            failures.append(self.refused(None, "UNSUPPORTED_BUNDLE_FORMAT"))
        if manifest.get("target_device_id_hex", "") != self.target["device_id_hex"]:
            failures.append(self.refused(None, "WRONG_TARGET"))
        if manifest.get("target_hardware", "") != self.target["hardware"]:
            raise NotFixed("wrong hardware at BeginProvision")
        if manifest.get("project_id_hex", "") != self.fixture["active_at_start"]["project_id_hex"]:
            raise NotFixed("another project at BeginProvision")
        if manifest.get("project_revision", 0) < self.active["revision"]:
            failures.append(self.refused(None, "ROLLBACK_REVISION"))
        if manifest.get("encoded_size", 0) > self.target["limits"]["max_bundle_bytes"]:
            failures.append(self.refused())
        if len(failures) > 1:
            raise NotFixed("the order of BeginProvision's checks")
        return failures[0] if failures else None

    def begin(self, payload):
        transaction = payload.get("transaction_id_hex", "")
        manifest = payload.get("manifest", {})
        replace = payload.get("replace_pending", False)
        if self.staging is not None and self.staging["transaction"] == transaction:
            if replace:
                raise NotFixed("replace_pending naming the pending transaction itself")
            if self.staging["manifest"] != manifest:
                # Not identical, so not a resume (usb.proto: resumed only when an identical
                # transaction resumed), and replacing the pending one is never implicit: the
                # one answer left is a refusal, and staging stays.
                return self.refused()
            return self.ok({"transaction_id_hex": transaction,
                            "next_offset": len(self.staging["bytes"]), "resumed": True})
        if self.staging is not None and not replace:
            # One staging slot, and replacing is explicitly confirmed, never implicit.
            if self.manifest_refusal(manifest) is not None:
                raise NotFixed("busy and a bad manifest: which refusal")
            return self.refused()
        if self.staging is None and replace:
            raise NotFixed("replace_pending with nothing pending")
        refusal = self.manifest_refusal(manifest)
        if refusal is not None:
            if self.staging is not None:
                raise NotFixed("whether a refused replace keeps the old staging")
            return refusal
        self.staging = {"transaction": transaction, "manifest": manifest, "bytes": b"",
                        "previous": None}
        return self.ok({"transaction_id_hex": transaction, "next_offset": 0, "resumed": False})

    def write(self, payload):
        staging = self.staging
        if staging is None or staging["transaction"] != payload.get("transaction_id_hex", ""):
            raise NotFixed("a chunk for a transaction that is not staged")
        offset = payload.get("offset", 0)
        data = bytes.fromhex(payload.get("data_hex", ""))
        staged = staging["bytes"]
        # Two chunks are accepted and nothing else: the contiguous next one, and an identical
        # rewrite of the previous one (docs/17 step 3). Every other chunk fails, and a refused
        # chunk leaves staging as it was, the previous chunk included (D-085).
        if offset == len(staged):
            if len(staged) + len(data) > staging["manifest"]["encoded_size"]:
                # Staging holds the declared size and no more (docs/17 steps 2 and 5).
                return self.refused()
            staging["bytes"] = staged + data
            staging["previous"] = (offset, data)
            return self.ok({"next_offset": len(staging["bytes"]), "duplicate_accepted": False})
        previous = staging["previous"]
        if previous is not None and offset == previous[0] and data == previous[1]:
            return self.ok({"next_offset": len(staged), "duplicate_accepted": True})
        # At the previous offset with other bytes, or another length, or anywhere else.
        return self.refused()

    def provision_status(self, payload):
        staging = self.staging
        if staging is None or staging["transaction"] != payload.get("transaction_id_hex", ""):
            raise NotFixed("GetProvisionStatus for a transaction that is not staged")
        return self.ok({"transaction_active": True,
                        "transaction_id_hex": staging["transaction"],
                        "manifest_sha256_hex": staging["manifest"]["sha256_hex"],
                        "next_offset": len(staging["bytes"]),
                        "declared_size": staging["manifest"]["encoded_size"]})

    def commit(self, payload):
        transaction = payload.get("transaction_id_hex", "")
        digest = payload.get("sha256_hex", "")
        size = payload.get("encoded_size", 0)
        staging = self.staging
        if staging is None:
            if transaction == self.active["transaction"]:
                if digest == self.active["sha256"] and size == self.active["length"]:
                    # Commit of the already-active transaction is idempotent.
                    return self.ok({"activated_project_revision": self.active["revision"],
                                    "already_active": True})
                # Its ID with another digest or size is not that commit, and with nothing
                # staged nothing else can commit (docs/17 step 5: exact length and SHA-256).
                return self.refused()
            raise NotFixed("a commit with nothing staged")
        if staging["transaction"] != transaction:
            if transaction == self.active["transaction"]:
                raise NotFixed("committing the active transaction while another is staged")
            # D-085: a wrong request is not a wrong transfer. Refused before the staged bytes
            # are examined, so staging stays.
            return self.refused()
        manifest = staging["manifest"]
        staged = staging["bytes"]
        if len(staged) != manifest["encoded_size"] or size != manifest["encoded_size"] \
                or digest != manifest["sha256_hex"]:
            # D-085: refused before the staged bytes are examined, so staging stays.
            return self.refused()
        if hashlib.sha256(staged).hexdigest() != manifest["sha256_hex"]:
            # D-085: the staged bytes fail verification, so staging is dropped.
            self.staging = None
            return self.refused()
        problem = self.content_problem(staged, manifest)
        if problem:
            # docs/17 Bundle contents: a content refusal carries BUNDLE_CONTENT_INVALID; its
            # status is not fixed. D-085: the bundle breaks a content rule, so staging goes.
            self.staging = None
            return self.refused(None, "BUNDLE_CONTENT_INVALID")
        self.active = {"revision": manifest["project_revision"], "transaction": transaction,
                       "sha256": manifest["sha256_hex"], "length": manifest["encoded_size"],
                       "dictionary": hashlib.sha256(
                           bytes.fromhex(self.schema.decode(
                               "obduck.provisioning.ProvisioningBundle",
                               staged)["signal_dictionary_hex"])).hexdigest()}
        self.staging = None
        return self.ok({"activated_project_revision": manifest["project_revision"],
                        "already_active": False})

    def content_problem(self, staged, manifest):
        """D-068 and docs/17 section Bundle contents, for a Hub, with D-084's addresses and
        D-086's factory MACs. Empty when the bundle passes, else the first rule it breaks."""
        try:
            bundle = self.schema.decode("obduck.provisioning.ProvisioningBundle", staged)
        except DecodeError as error:
            return "does not decode: {0}".format(error)

        def nonzero(value, size):
            raw = bytes.fromhex(value)
            return len(raw) == size and any(raw)

        def unicast(value):
            raw = bytes.fromhex(value)
            return len(raw) == 6 and any(raw) and not raw[0] & 0x01

        checks = [
            bundle.get("format_version") == 1,
            bundle.get("project_id_hex") == manifest["project_id_hex"],
            bundle.get("project_revision", 0) == manifest["project_revision"],
            bundle.get("project_revision", 0) >= self.active["revision"],
            bundle.get("device_id_hex") == self.target["device_id_hex"],
            bundle.get("role") == self.target["device_kind"],
            bundle.get("hardware") == self.target["hardware"],
            1 <= bundle.get("espnow_channel", 0) <= 11,
            nonzero(bundle.get("broadcast_key_hex", ""), 32),
            bytes.fromhex(bundle.get("signal_dictionary_hex", "")).startswith(CANONICAL_HEADER),
            not bundle.get("hub_device_id_hex") and not bundle.get("hub_pair_root_hex"),
            bool(bundle.get("roster")),
        ]
        if not all(checks):
            return "a D-068 rule"
        # D-084: a Hub's own address is 0, and every roster entry's is 0x20 to 0x3F, unique
        # within the roster; an entry without one is invalid (D-086 item 3).
        if bundle.get("logical_address", 0) != 0:
            return "ADDRESS_INVALID: the Hub's own address"
        seen_ids = {self.target["device_id_hex"]}
        seen_addresses = set()
        seen_macs = set()
        for index, entry in enumerate(bundle.get("roster", [])):
            if not (nonzero(entry.get("device_id_hex", ""), 16)
                    and entry.get("device_id_hex") not in seen_ids
                    and unicast(entry.get("factory_mac_hex", ""))
                    and entry.get("role") == 3
                    and nonzero(entry.get("pair_root_hex", ""), 32)):
                return "a D-068 rule at roster[{0}]".format(index)
            address = entry.get("logical_address", 0)
            if not 0x20 <= address <= 0x3F:
                return "ADDRESS_INVALID at roster[{0}]".format(index)
            if address in seen_addresses:
                return "ADDRESS_CONFLICT at roster[{0}]".format(index)
            # D-086 item 7: two entries with one factory MAC, named at the second.
            if entry["factory_mac_hex"] in seen_macs:
                return "MAC_CONFLICT at roster[{0}]".format(index)
            seen_ids.add(entry.get("device_id_hex"))
            seen_addresses.add(address)
            seen_macs.add(entry["factory_mac_hex"])
        return ""

    def abort(self, payload):
        transaction = payload.get("transaction_id_hex", "")
        if self.staging is not None and self.staging["transaction"] == transaction:
            self.staging = None
            return self.ok({"staging_cleared": True})
        # Not the staged transaction: nothing is cleared. OK or a refusal is not fixed.
        return {"outcome": "not_fixed", "fields": {"staging_cleared": False},
                "not_fixed": ["status", "detail_code"]}

    # Live telemetry ----------------------------------------------------------------------

    def subscribe(self, payload):
        if self.subscribed:
            raise NotFixed("subscribing while subscribed")
        hz = payload.get("requested_hz", 0)
        if hz == 0:
            raise NotFixed("a zero rate")
        expected = payload.get("expected_dictionary_sha256_hex", "")
        if expected and expected != self.active["dictionary"]:
            return self.refused()
        self.subscribed = True
        self.subscription_dictionary = self.active["dictionary"]
        return self.ok({"granted_hz": {"at_most": hz},
                        "dictionary_sha256_hex": self.active["dictionary"],
                        "max_signals_per_event": self.target["limits"]["max_telemetry_signals"]})

    def unsubscribe(self, payload):
        was = self.subscribed
        self.subscribed = False
        self.subscription_dictionary = None
        return self.ok({"was_subscribed": was})


# ---------------------------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------------------------

class ExchangeVectorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.document = load(VECTOR)
        authority = load(AUTHORITY)
        cls.codes = authority["status_codes"]
        cls.details = authority["detail_codes"]
        cls.types = {entry["name"]: entry["message_type"] for entry in authority["types"]}
        cls.fixture = cls.document["fixture"]
        cls.bundles = cls.fixture["bundles"]
        cls.schema = Schema()

    def requests(self):
        for scenario in self.document["scenarios"]:
            for step in scenario["steps"]:
                if step["op"] == "request":
                    yield scenario, step

    def answers(self, expect):
        """Every answer object an expectation offers."""
        if "any_of" in expect:
            return expect["any_of"]
        return [expect]

    def bundle_bytes(self, name):
        return bytes.fromhex(self.bundles[name]["encoded_hex"])

    def label(self, scenario, step):
        return scenario["name"] + "/" + step.get("name", step["op"])

    # Registries and shape ----------------------------------------------------------------

    def test_names_agree_with_the_usb_registries(self):
        for scenario, step in self.requests():
            label = self.label(scenario, step)
            if step["type_name"] == "unregistered":
                self.assertNotIn(step["message_type"], self.types.values(), label)
            else:
                self.assertEqual(self.types[step["type_name"]], step["message_type"], label)
            for answer in self.answers(step["expect"]):
                if "status_name" in answer:
                    self.assertEqual(self.codes[answer["status_name"]], answer["status"], label)
                else:
                    self.assertNotIn("status", answer, label)
                if "detail_name" in answer:
                    self.assertEqual(self.details[answer["detail_name"]], answer["detail_code"],
                                     label)
                else:
                    self.assertNotIn("detail_code", answer, label)
        for scenario in self.document["scenarios"]:
            for step in scenario["steps"]:
                if step["op"] == "event":
                    self.assertEqual(self.types["TelemetryEvent"], step["message_type"])

    def test_the_fixture_matches_the_documents(self):
        target = self.fixture["target"]
        self.assertEqual(target["supported"], {"min_major": 1, "max_major": 1, "max_minor": 0})
        self.assertEqual(target["limits"]["max_record_payload"], 2048)      # usb.proto
        self.assertLessEqual(target["limits"]["max_provision_chunk"], 1024)  # docs/17 step 3
        self.assertEqual(target["limits"]["max_telemetry_signals"], 16)    # D-081
        self.assertEqual(self.fixture["chunk_bytes"], target["limits"]["max_provision_chunk"])
        mac = bytes.fromhex(target["factory_wifi_mac_hex"])
        self.assertEqual(len(mac), 6)
        self.assertFalse(mac[0] & 0x01)
        for value in [target["device_id_hex"], self.fixture["other_device_id_hex"],
                      self.fixture["active_at_start"]["project_id_hex"]]:
            self.assertEqual(len(bytes.fromhex(value)), 16)
            self.assertTrue(any(bytes.fromhex(value)))
        transactions = list(self.fixture["transactions"].values())
        self.assertEqual(len(set(transactions)), len(transactions))
        for value in transactions:
            self.assertEqual(len(bytes.fromhex(value)), 16)
        self.assertEqual(self.bundles["B7"]["project_revision"],
                         self.fixture["active_at_start"]["project_revision"])
        b8 = self.bundles["B8"]["length"]
        self.assertGreater(b8, 2 * self.fixture["chunk_bytes"])  # three chunks, so a previous one

    def test_steps_are_named_once_and_references_point_backwards(self):
        for scenario in self.document["scenarios"]:
            self.assertIn(scenario["item"], (4, 5, 6))
            self.assertTrue(set(scenario["endpoints"]) <= {"firmware", "console"})
            names = {}
            for step in scenario["steps"]:
                self.assertIn(step["op"], OPS, scenario["name"])
                if step["op"] not in ("request", "event"):
                    continue
                label = self.label(scenario, step)
                self.assertNotIn(step["name"], names, label)
                names[step["name"]] = step
                if step["op"] != "request":
                    continue
                targets = [answer.get("same_response_as") for answer in
                           self.answers(step["expect"])]
                for target in targets:
                    if target is not None:
                        self.assertIn(target, names, label)
                        self.assertEqual(names[target]["request_id"], step["request_id"], label)
                        self.assertEqual(names[target]["request"]["payload_hex"],
                                         step["request"]["payload_hex"], label)
                retry_of = step["console"].get("retry_of")
                if retry_of is not None:
                    self.assertEqual(step["console"]["role"], "retry", label)
                    self.assertIn(retry_of, names, label)
                    self.assertEqual(names[retry_of]["request_id"], step["request_id"], label)
                    self.assertEqual(names[retry_of]["request"]["payload_hex"],
                                     step["request"]["payload_hex"], label)

    def test_console_roles_and_readings_are_well_formed(self):
        readings = {reading["id"] for reading in self.document["readings"]}
        for scenario, step in self.requests():
            label = self.label(scenario, step)
            console = step["console"]
            self.assertIn(console["role"], ROLES, label)
            if "must" in console:
                self.assertTrue(console["basis"].strip(), label)
            if console["role"] == "retry":
                self.assertIn("retry_of", console, label)
            if console["role"] == "must_not_send":
                self.assertTrue("driven_with" in console or "console_inputs" in scenario, label)
            if "console" not in scenario["endpoints"]:
                self.assertEqual(console["role"], "runner_built", label)
            if scenario["endpoints"] == ["console"]:
                self.assertIn(console["role"], ("sends", "may_send", "must_not_send"), label)
            for reading in step.get("rests_on", []):
                self.assertIn(reading, readings, label)

    def test_every_g2_case_appears(self):
        seen = set()
        for scenario in self.document["scenarios"]:
            for step in scenario["steps"]:
                if step["op"] in ("reboot", "reconnect", "reconnect_after_commit"):
                    seen.add(step["op"])
                if step["op"] == "event":
                    event = self.schema.decode("obduck.usb.TelemetryEvent",
                                               bytes.fromhex(step["payload_hex"]), bounded=False)
                    if len(event.get("ages", [])) == 9 and len(event.get("signals", [])) <= 16 \
                            and step["decode"] == "fails":
                        seen.add("event_with_a_ninth_age")
                    continue
                if step["op"] != "request":
                    continue
                expect = step["expect"]
                kind = step["type_name"]
                if kind == "Hello":
                    seen.add(("hello_major", step["header"]["major"], step["header"]["minor"] > 0))
                for answer in self.answers(expect):
                    seen.add((kind, answer.get("outcome"), answer.get("status_name"),
                              answer.get("detail_name")))
                    fields = answer.get("fields", {})
                    if fields.get("duplicate_accepted"):
                        seen.add("duplicate_chunk")
                    if fields.get("already_active"):
                        seen.add("duplicate_commit")
                    if fields.get("resumed"):
                        seen.add("resumed")
                    if kind == "UnsubscribeTelemetry" and fields.get("was_subscribed") is False:
                        seen.add("idempotent_unsubscribe")
                if "any_of" in expect:
                    seen.add("cache_may_replay")
        required = [
            ("hello_major", 1, False), ("hello_major", 1, True), ("hello_major", 2, False),
            ("GetStatus", "ok", "OK", None),
            ("SubscribeTelemetry", "refused", "REQUEST_ID_CONFLICT", None), "cache_may_replay",
            ("BeginProvision", "ok", "OK", None), ("WriteProvisionChunk", "ok", "OK", None),
            ("GetProvisionStatus", "ok", "OK", None), ("CommitProvision", "ok", "OK", None),
            ("AbortProvision", "ok", "OK", None),
            "duplicate_chunk", ("WriteProvisionChunk", "refused", None, None),
            ("BeginProvision", "refused", None, "WRONG_TARGET"),
            ("BeginProvision", "refused", None, "ROLLBACK_REVISION"),
            ("BeginProvision", "refused", None, None),
            ("CommitProvision", "refused", None, None), "duplicate_commit", "resumed",
            ("CommitProvision", "refused", None, "BUNDLE_CONTENT_INVALID"),
            "reboot", "reconnect", "reconnect_after_commit",
            ("SubscribeTelemetry", "ok", "OK", None), ("UnsubscribeTelemetry", "ok", "OK", None),
            "idempotent_unsubscribe", "event_with_a_ninth_age",
        ]
        for case in required:
            self.assertIn(case, seen)

    # Bytes -------------------------------------------------------------------------------

    @unittest.skipIf(shutil.which("protoc") is None, "protoc is not installed")
    def test_every_hex_reencodes_from_its_text(self):
        for name, bundle in self.bundles.items():
            self.assertEqual(protoc_encode("obduck.provisioning.ProvisioningBundle",
                                           "provisioning.proto", bundle["protoc_text"]),
                             bundle["encoded_hex"], name)
        for scenario in self.document["scenarios"]:
            for step in scenario["steps"]:
                label = self.label(scenario, step)
                if step["op"] == "event":
                    self.assertEqual(protoc_encode(step["message"], "usb.proto",
                                                   step["protoc_text"]),
                                     step["payload_hex"], label)
                    continue
                if step["op"] != "request":
                    continue
                request = step["request"]
                if "protoc_text" in request:
                    self.assertEqual(protoc_encode(request["message"], "usb.proto",
                                                   request["protoc_text"]),
                                     request["payload_hex"], label)
                else:
                    self.assertTrue(request["payload_note"].strip(), label)
                for key in ("response", "alternate_response"):
                    if key in step:
                        response = step[key]
                        self.assertEqual(protoc_encode(response["message"], "usb.proto",
                                                       response["protoc_text"]),
                                         response["hex"], label + " " + key)

    def test_digests_and_lengths_recompute(self):
        dictionary = self.fixture["dictionary"]
        for name, bundle in self.bundles.items():
            encoded = self.bundle_bytes(name)
            self.assertEqual(len(encoded), bundle["length"], name)
            self.assertEqual(hashlib.sha256(encoded).hexdigest(), bundle["sha256_hex"], name)
            decoded = self.schema.decode("obduck.provisioning.ProvisioningBundle", encoded)
            self.assertEqual(decoded.get("format_version"), bundle["format_version"], name)
            self.assertEqual(decoded.get("project_revision"), bundle["project_revision"], name)
            self.assertEqual(decoded.get("device_id_hex"), bundle["device_id_hex"], name)
            text = bytes.fromhex(decoded["signal_dictionary_hex"])
            self.assertTrue(text.startswith(CANONICAL_HEADER), name)
            self.assertEqual(len(text), dictionary["length"], name)
            self.assertEqual(hashlib.sha256(text).hexdigest(), dictionary["sha256_hex"], name)
        self.assertEqual(self.fixture["active_at_start"]["dictionary_sha256_hex"],
                         dictionary["sha256_hex"])
        self.assertNotEqual(self.fixture["other_dictionary_sha256_hex"], dictionary["sha256_hex"])
        # The tampered bundle differs from B8 in exactly one byte and nowhere in length.
        b8, tampered = self.bundle_bytes("B8"), self.bundle_bytes("B8_TAMPERED")
        self.assertEqual(len(b8), len(tampered))
        self.assertEqual(sum(1 for a, b in zip(b8, tampered) if a != b), 1)

    def test_request_fields_are_what_the_payload_carries(self):
        for scenario, step in self.requests():
            label = self.label(scenario, step)
            request = step["request"]
            payload = bytes.fromhex(request["payload_hex"])
            if request["message"] is None:
                self.assertEqual(payload, b"", label)
                continue
            decoded = self.schema.decode(request["message"], payload)
            fields = dict(request["fields"])
            if step["type_name"] == "WriteProvisionChunk":
                reference = fields.pop("data")
                data = bytearray(self.bundle_bytes(reference["bundle"])[reference["start"]:
                                                                         reference["end"]])
                if "xor_01_at" in reference:
                    data[reference["xor_01_at"]] ^= 0x01
                self.assertEqual(decoded.get("data_hex", ""), bytes(data).hex(), label)
                self.assertLessEqual(len(data), self.fixture["chunk_bytes"], label)
            describes = fields.pop("describes", None)
            overrides = fields.pop("manifest_overrides", [])
            deviation = fields.pop("note", None)
            self.assert_fields(request["message"], fields, decoded, label)
            if describes is None:
                continue
            bundle = self.bundles[describes]
            if step["type_name"] == "BeginProvision":
                derived = {
                    "bundle_format_version": bundle["format_version"],
                    "target_device_id_hex": bundle["device_id_hex"],
                    "target_hardware": self.fixture["target"]["hardware"],
                    "project_id_hex": self.fixture["active_at_start"]["project_id_hex"],
                    "project_revision": bundle["project_revision"],
                    "encoded_size": bundle["length"],
                    "decoded_size_limit": bundle["length"],
                    "sha256_hex": bundle["sha256_hex"],
                }
                for key, value in derived.items():
                    if key in overrides:
                        self.assertNotEqual(decoded["manifest"].get(key), value, label + " " + key)
                    else:
                        self.assertEqual(decoded["manifest"].get(key), value, label + " " + key)
            if step["type_name"] == "CommitProvision":
                matches = (decoded.get("sha256_hex") == bundle["sha256_hex"]
                           and decoded.get("encoded_size") == bundle["length"])
                self.assertEqual(matches, deviation is None, label)

    def assert_fields(self, message, expected, actual, label):
        for key, value in expected.items():
            base, spec = self.schema.field(message, key)
            got = actual.get(key, self.schema.default(spec))
            if isinstance(value, dict) and set(value) == {"at_most"}:
                self.assertLessEqual(got, value["at_most"], label + " " + key)
            elif isinstance(value, dict):
                self.assert_fields(spec["type"], value, got, label + " " + key)
            else:
                self.assertEqual(got, value, label + " " + key)

    def test_played_responses_agree_with_expectations(self):
        for scenario, step in self.requests():
            label = self.label(scenario, step)
            expect = step["expect"]
            if expect.get("response") == "none":
                self.assertNotIn("response", step, label)
                continue
            pairs = [("response", self.answers(expect)[0])]
            if "any_of" in expect:
                pairs.append(("alternate_response", expect["any_of"][1]))
            else:
                self.assertNotIn("alternate_response", step, label)
            responses = {}
            for key, answer in pairs:
                response = step[key]
                if "same_response_as" in answer:
                    continue
                decoded = self.schema.decode(response["message"],
                                             bytes.fromhex(response["hex"]))
                preamble = decoded.get("status", {})
                placeholder = response.get("placeholder", [])
                if answer["outcome"] == "ok":
                    self.assertEqual(placeholder, [], label)
                    self.assertEqual(preamble.get("status", 0), 0, label)
                else:
                    self.assertEqual(placeholder, answer.get("not_fixed", []), label)
                    if answer["outcome"] == "refused":
                        self.assertNotEqual(preamble.get("status", 0), 0, label)
                if "status" in answer:
                    self.assertEqual(preamble.get("status", 0), answer["status"], label)
                if "detail_code" in answer:
                    self.assertEqual(preamble.get("detail_code", 0), answer["detail_code"], label)
                self.assert_fields(response["message"], answer.get("fields", {}), decoded,
                                   label + " " + key)
                responses[key] = response["hex"]

    def test_a_replay_carries_the_bytes_it_replays(self):
        for scenario in self.document["scenarios"]:
            responses = {}
            for step in scenario["steps"]:
                if step["op"] != "request" or "response" not in step:
                    continue
                first = self.answers(step["expect"])[0]
                if "same_response_as" in first:
                    self.assertEqual(responses[first["same_response_as"]], step["response"]["hex"],
                                     self.label(scenario, step))
                responses[step["name"]] = step["response"]["hex"]

    # The model ---------------------------------------------------------------------------

    def test_the_model_holds_d084s_and_d086s_content_rules(self):
        # Each content breaker fails for the one rule it breaks, so a model without that rule
        # would commit it and disagree with the corpus; the bundles the corpus commits pass.
        device = Device(self.fixture, self.bundles, self.schema, self.codes, self.details, set())
        expected = {"B8_ADDRESS_TWICE": "ADDRESS_CONFLICT at roster[1]",
                    "B8_ADDRESS_0X40": "ADDRESS_INVALID at roster[1]",
                    "B8_NO_ADDRESS": "ADDRESS_INVALID at roster[1]",
                    "B8_MAC_TWICE": "MAC_CONFLICT at roster[1]"}
        for name, bundle in self.bundles.items():
            manifest = {"project_id_hex": self.fixture["active_at_start"]["project_id_hex"],
                        "project_revision": bundle["project_revision"]}
            problem = device.content_problem(self.bundle_bytes(name), manifest)
            if name in expected:
                self.assertEqual(problem, expected[name], name)
            elif name in ("B7", "B8", "B8_OTHER"):
                self.assertEqual(problem, "", name)

    def test_every_scenario_replays_through_the_model(self):
        registry = set(self.types.values())
        for scenario in self.document["scenarios"]:
            if "firmware" not in scenario["endpoints"]:
                continue
            device = Device(self.fixture, self.bundles, self.schema, self.codes, self.details,
                            registry)
            for step in scenario["steps"]:
                label = self.label(scenario, step)
                if step["op"] in ("reconnect", "reboot", "reconnect_after_commit"):
                    device.lifecycle(step["op"])
                    continue
                if step["op"] == "event":
                    self.assertTrue(device.subscribed, label)
                    try:
                        event = self.schema.decode("obduck.usb.TelemetryEvent",
                                                   bytes.fromhex(step["payload_hex"]))
                    except DecodeError:
                        event = None
                    self.assertEqual(step["decode"], "fails" if event is None else "ok", label)
                    renders = event is not None and \
                        event.get("dictionary_sha256_hex") == device.subscription_dictionary
                    self.assertEqual(step["console"]["renders"], renders, label)
                    continue
                request = step["request"]
                payload = self.schema.decode(request["message"],
                                             bytes.fromhex(request["payload_hex"])) \
                    if request["message"] else {}
                try:
                    answer = device.request(step, payload)
                except NotFixed as error:
                    self.fail("{0}: the documents do not fix this: {1}".format(label, error))
                answer["state_after"] = device.state()
                expected = {key: value for key, value in step["expect"].items() if key != "basis"}
                self.assertEqual(expected, answer, label)


if __name__ == "__main__":
    unittest.main()
