#!/usr/bin/env python3
"""Generate wire-format vector classes 10 and 11, the V1 end-to-end envelopes (D-097, D-098).

    python3 tools/vectors/gen_envelopes_v1.py           write admin_envelope_v1.json and management_envelope_v1.json
    python3 tools/vectors/gen_envelopes_v1.py --check   compare with the committed files

Built from `14-wire-format.md` § *V1 end-to-end envelopes — frozen*: the keys, every envelope of
the byte-exact sections, and the targets' answers in each scenario, which come from the
reference models below (A's roster and runtime policies, C's management policy). The models are
the specification's check orders written as code. `tools/tests/test_v1_vectors.py` recomputes
the keys, headers, ciphertexts and tags with `cryptography`.

The bodies are protobuf, encoded by hand in the canonical form the section requires, from the
field tables there. `schema/admin.proto` is written from the same tables by the slice that
implements the envelopes; each body carries `protoc_text` so that slice can prove its schema
against these bytes with `protoc --encode`.

Every key and identifier here is a public test pattern (D-060).
"""

import os
import struct
import sys
from collections import OrderedDict

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from vectors import primitives as p  # noqa: E402

ADMIN_FILE = "admin_envelope_v1.json"
MANAGEMENT_FILE = "management_envelope_v1.json"

MAGIC = 0xAE
MAJOR = 1
MINOR = 0
HEADER_BYTES = 52
TAG_BYTES = 16
MAX_BODY_BYTES = 512

PURPOSE = {"ROSTER": 0x01, "RUNTIME": 0x02, "MANAGEMENT": 0x03}
DIRECTION = {"CONSOLE_TO_TARGET": 0x01, "TARGET_TO_CONSOLE": 0x02}
ROSTER_KINDS = {"ADMIN_CHALLENGE_REQUEST": 0x01, "ADMIN_CHALLENGE": 0x02, "ROSTER_REQUEST": 0x03, "ROSTER_RESULT": 0x04}
RUNTIME_KINDS = {"RUNTIME_COMMAND": 0x01, "RUNTIME_RESULT": 0x02}
MANAGEMENT_KINDS = {"MANAGEMENT_CHALLENGE_REQUEST": 0x01, "MANAGEMENT_CHALLENGE": 0x02,
                    "MANAGEMENT_REQUEST": 0x03, "MANAGEMENT_RESULT": 0x04}
REQUEST_KINDS = {
    PURPOSE["ROSTER"]: (ROSTER_KINDS["ADMIN_CHALLENGE_REQUEST"], ROSTER_KINDS["ROSTER_REQUEST"]),
    PURPOSE["RUNTIME"]: (RUNTIME_KINDS["RUNTIME_COMMAND"],),
    PURPOSE["MANAGEMENT"]: (MANAGEMENT_KINDS["MANAGEMENT_CHALLENGE_REQUEST"], MANAGEMENT_KINDS["MANAGEMENT_REQUEST"]),
}
ANSWER_KINDS = {
    PURPOSE["ROSTER"]: (ROSTER_KINDS["ADMIN_CHALLENGE"], ROSTER_KINDS["ROSTER_RESULT"]),
    PURPOSE["RUNTIME"]: (RUNTIME_KINDS["RUNTIME_RESULT"],),
    PURPOSE["MANAGEMENT"]: (MANAGEMENT_KINDS["MANAGEMENT_CHALLENGE"], MANAGEMENT_KINDS["MANAGEMENT_RESULT"]),
}

STATUS = {"OK": 0, "INVALID_ARGUMENT": 1, "UNSUPPORTED": 2, "WRONG_STATE": 3, "PERMISSION_DENIED": 4,
          "BUSY": 5, "NOT_FOUND": 6, "INTEGRITY_FAILED": 7, "OUT_OF_SPACE": 8, "REQUEST_ID_CONFLICT": 9,
          "UNSUPPORTED_MAJOR": 10, "INTERNAL_ERROR": 11}
DEVICE_ROLE = {"HUB": 1, "BRIDGE": 2, "GAUGE": 3}

CHALLENGE_LIFETIME_US = 60_000_000
MAX_OUTSTANDING_CHALLENGES = 4
CHALLENGES_PER_SECOND = 4
ROSTER_EXPIRY_MAX_US = 600_000_000
RUNTIME_DEADLINE_MAX_US = 30_000_000
GAUGE_ADDRESS_FIRST = 0x20
GAUGE_ADDRESS_LAST = 0x3F
HUB_ADDRESS = 0x01

# Fixed inputs. project_id and the Hub's ID are pair_root_kdf_v1.json's.
PROJECT_ID = bytes.fromhex("00112233445566778899aabbccddeeff")
OTHER_PROJECT_ID = bytes.fromhex("ffeeddccbbaa99887766554433221100")
HUB_ID = bytes.fromhex("102132435465768798a9babcbddcedfe")
GAUGE_ID = bytes.fromhex("2031425364758697a8b9cadbecfd0e1f")
OTHER_GAUGE_ID = bytes.fromhex("3041526374859607b8c9daebfc0d1e2f")
EXISTING_GAUGE_ID = bytes.fromhex("4051627384950617c8d9eafb0c1d2e3f")
PROJECT_ADMIN_KEY = bytes(range(0x60, 0x80))
DEVICE_MANAGEMENT_ROOT = bytes(range(0xA0, 0xC0))
OTHER_DEVICE_MANAGEMENT_ROOT = bytes(range(0xC0, 0xE0))
CONSOLE_ID = bytes(range(0xC0, 0xD0))
HUB_BOOT_1 = bytes(range(0xB0, 0xC0))
HUB_BOOT_2 = bytes(range(0xE0, 0xF0))
GAUGE_BOOT_1 = bytes(range(0x30, 0x40))
GAUGE_BOOT_2 = bytes(range(0x70, 0x80))
A_TO_C_ROOT = bytes(range(0x80, 0xA0))
GAUGE_MAC = bytes.fromhex("7cdfa18215cb")
EXISTING_GAUGE_MAC = bytes.fromhex("7cdfa10f22dd")
HUB_MAC = bytes.fromhex("7cdfa1a0b0c1")
TRANSACTION_1 = bytes(range(0xD0, 0xE0))
TRANSACTION_2 = bytes(range(0xE0, 0xF0))
CONFIGURATION_SHA256 = p.sha256(b"obduck/class10/gauge-configuration")
BASE_CONFIGURATION_SHA256 = p.sha256(b"obduck/class11/partial-configuration")
DICTIONARY_SHA256 = p.sha256(b"obduck/class10/dictionary")
B_HELD_KEY = p.sha256(b"obduck/class10/a-key-the-bridge-holds")

HUB_ACTIVE_REVISION = 7
HUB_BOOT_STATE_REVISION = 4
HUB_ACTIVE_PLAN = 1
RESULT_CACHE_ENTRIES = 16
GAUGE_ACTIVE_REVISION = 3


def nonce_for(tag):
    return p.sha256(("obduck/v1-envelope/nonce/" + tag).encode("ascii"))[:12]


def challenge_id(tag, index):
    return p.sha256("obduck/{0}/challenge/{1}".format(tag, index).encode("ascii"))[:16]


# ---------------------------------------------------------------------------------------------
# Keys
# ---------------------------------------------------------------------------------------------

def admin_keys(admin_key=PROJECT_ADMIN_KEY, project_id=PROJECT_ID, hub_id=HUB_ID):
    salt = p.sha256(p.label("OBDuck/project-admin/salt/v1") + project_id + hub_id)
    prk = p.hkdf_extract(salt, admin_key)

    def expand(text):
        return p.hkdf_expand(prk, p.label(text), 32)

    return OrderedDict([
        ("salt", salt),
        ("prk", prk),
        ("roster_c2h", expand("OBDuck/project-admin/roster/console-to-hub/v1")),
        ("roster_h2c", expand("OBDuck/project-admin/roster/hub-to-console/v1")),
        ("runtime_c2h", expand("OBDuck/project-admin/runtime/console-to-hub/v1")),
        ("runtime_h2c", expand("OBDuck/project-admin/runtime/hub-to-console/v1")),
    ])


def management_keys(root=DEVICE_MANAGEMENT_ROOT, project_id=PROJECT_ID, device_id=GAUGE_ID):
    salt = p.sha256(p.label("OBDuck/device-management/salt/v1") + project_id + device_id)
    prk = p.hkdf_extract(salt, root)
    return OrderedDict([
        ("salt", salt),
        ("prk", prk),
        ("mgmt_c2d", p.hkdf_expand(prk, p.label("OBDuck/device-management/console-to-device/v1"), 32)),
        ("mgmt_d2c", p.hkdf_expand(prk, p.label("OBDuck/device-management/device-to-console/v1"), 32)),
    ])


ADMIN_KEYS = admin_keys()
MGMT_KEYS = management_keys()


# ---------------------------------------------------------------------------------------------
# Envelope
# ---------------------------------------------------------------------------------------------

def envelope_header(purpose, direction, kind, body_length, project_id, target_id, nonce, magic=MAGIC, major=MAJOR, minor=MINOR):
    return struct.pack("<BBBBBBH", magic, major, minor, purpose, direction, kind, body_length) + project_id + target_id + nonce


def seal_envelope(key, purpose, direction, kind, project_id, target_id, nonce, body, **header_overrides):
    head = envelope_header(purpose, direction, kind, len(body), project_id, target_id, nonce, **header_overrides)
    return head + p.aead_seal(key, nonce, head, body)


def parse_envelope(data):
    """Returns the header fields, or a refusal detail name when the bytes are not an envelope."""
    if len(data) < HEADER_BYTES + TAG_BYTES:
        return None, ("INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
    magic, major, minor, purpose, direction, kind, body_length = struct.unpack_from("<BBBBBBH", data, 0)
    if magic != MAGIC:
        return None, ("INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
    if major != MAJOR:
        return None, ("UNSUPPORTED_MAJOR", "NONE")
    if body_length > MAX_BODY_BYTES or len(data) != HEADER_BYTES + body_length + TAG_BYTES:
        return None, ("INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
    fields = {
        "purpose": purpose, "direction": direction, "kind": kind,
        "project_id": data[8:24], "target_id": data[24:40], "nonce": data[40:52],
        "aad": data[:HEADER_BYTES], "sealed": data[HEADER_BYTES:],
    }
    return fields, None


# ---------------------------------------------------------------------------------------------
# Protobuf bodies: encoders, text, and a small strict decoder
# ---------------------------------------------------------------------------------------------

def tx(name, value):
    if isinstance(value, bytes):
        return "{0}: {1}".format(name, p.text_bytes(value))
    if isinstance(value, bool):
        return "{0}: {1}".format(name, "true" if value else "false")
    return "{0}: {1}".format(name, value)


class Body:
    """Encoded bytes plus the protoc text that reproduces them."""

    def __init__(self, message, encoded, text, fields):
        self.message = message
        self.encoded = encoded
        self.text = text
        self.fields = fields

    def describe(self):
        return {"message": self.message, "fields": self.fields, "protoc_text": self.text, "body_hex": self.encoded.hex()}


def jsonable(value):
    if isinstance(value, bytes):
        return value.hex()
    if isinstance(value, dict):
        return {key: jsonable(item) for key, item in value.items()}
    return value


def scalar_message(message, schema, values):
    """Encode a flat message. schema: [(number, name, kind)] with kind in uint/bool/bytes/enum."""
    encoded = b""
    text = []
    for number, name, kind in schema:
        value = values.get(name)
        if value is None:
            continue
        if kind == "bytes":
            encoded += p.pb_bytes(number, value)
            if value:
                text.append(tx(name, value))
        elif kind == "bool":
            encoded += p.pb_bool(number, value)
            if value:
                text.append(tx(name, True))
        else:
            encoded += p.pb_uint(number, value)
            if value:
                text.append(tx(name, value))
    return Body(message, encoded, "\n".join(text), jsonable({k: v for k, v in values.items() if v is not None}))


CHALLENGE_SCHEMA = [(1, "challenge_id", "bytes"), (2, "boot_nonce", "bytes"), (3, "project_revision", "uint"),
                    (4, "uptime_us", "uint"), (5, "expires_uptime_us", "uint")]
STAGE_MEMBER_SCHEMA = [(1, "device_id", "bytes"), (2, "factory_mac", "bytes"), (3, "role", "enum"),
                       (4, "pair_root", "bytes"), (5, "logical_address", "uint"), (6, "configuration_sha256", "bytes")]
ROSTER_REQUEST_SCHEMA = [(1, "challenge_id", "bytes"), (2, "boot_nonce", "bytes"), (3, "current_revision", "uint"),
                         (4, "next_revision", "uint"), (5, "transaction_id", "bytes"), (6, "expires_uptime_us", "uint")]
ROSTER_RESULT_SCHEMA = [(1, "challenge_id", "bytes"), (2, "transaction_id", "bytes"), (3, "status", "enum"),
                        (4, "detail_code", "uint"), (5, "project_revision", "uint"), (6, "pending_revision", "uint"),
                        (7, "already_applied", "bool")]
INSTALL_PEER_SCHEMA = [(1, "hub_device_id", "bytes"), (2, "hub_mac", "bytes"), (3, "hub_logical_address", "uint"),
                       (4, "a_to_c_pair_root", "bytes")]
MANAGEMENT_REQUEST_SCHEMA = [(1, "challenge_id", "bytes"), (2, "boot_nonce", "bytes"), (3, "current_revision", "uint"),
                             (4, "next_revision", "uint"), (5, "transaction_id", "bytes"), (6, "base_configuration_sha256", "bytes")]
MANAGEMENT_RESULT_SCHEMA = [(1, "challenge_id", "bytes"), (2, "transaction_id", "bytes"), (3, "status", "enum"),
                            (4, "detail_code", "uint"), (5, "project_revision", "uint"), (6, "already_applied", "bool")]
COMMAND_RESULT_SCHEMA = [(1, "request_id", "uint"), (2, "status", "enum"), (3, "detail_code", "uint"), (4, "state_revision", "uint")]
STATUS_REPORT_SCHEMA = [(1, "project_id", "bytes"), (2, "hub_device_id", "bytes"), (3, "project_revision", "uint"),
                        (4, "state_revision", "uint"), (5, "boot_nonce", "bytes"), (6, "can_mode", "enum"),
                        (7, "streaming", "bool"), (8, "logging", "bool"), (11, "dictionary_sha256", "bytes"),
                        (14, "uptime_us", "uint")]


def empty(message):
    return Body(message, b"", "", {})


def with_oneof(message, schema, values, oneof_number, oneof_name, inner):
    head = scalar_message(message, schema, values)
    encoded = head.encoded + p.pb_message(oneof_number, inner.encoded)
    inner_text = inner.text.replace("\n", " ")
    text = head.text + ("\n" if head.text else "") + "{0} {{{1}}}".format(oneof_name, (" " + inner_text + " ") if inner_text else "")
    fields = dict(head.fields)
    fields[oneof_name] = inner.fields
    return Body(message, encoded, text, fields)


def stage_member(device_id=GAUGE_ID, mac=GAUGE_MAC, role=DEVICE_ROLE["GAUGE"], root=A_TO_C_ROOT, address=0x21,
                 configuration=CONFIGURATION_SHA256):
    return scalar_message("obduck.admin.StageMember", STAGE_MEMBER_SCHEMA, {
        "device_id": device_id, "factory_mac": mac, "role": role, "pair_root": root,
        "logical_address": address, "configuration_sha256": configuration})


def roster_request(challenge, boot, current, nxt, transaction, expires, op_name, op_body):
    numbers = {"stage_member": 10, "abort_transaction": 11, "remove_member": 12, "rotate_broadcast_key": 13}
    return with_oneof("obduck.admin.RosterRequest", ROSTER_REQUEST_SCHEMA, {
        "challenge_id": challenge, "boot_nonce": boot, "current_revision": current, "next_revision": nxt,
        "transaction_id": transaction, "expires_uptime_us": expires}, numbers[op_name], op_name, op_body)


def command_request(request_id, kind, args, boot=HUB_BOOT_1, sender=CONSOLE_ID, revision=HUB_ACTIVE_REVISION):
    head = scalar_message("obduck.ctl.CommandRequest",
                          [(1, "sender_id", "bytes"), (2, "request_id", "uint"), (3, "project_revision", "uint"), (4, "boot_nonce", "bytes")],
                          {"sender_id": sender, "request_id": request_id, "project_revision": revision, "boot_nonce": boot})
    if kind is None:
        return head
    if kind == "get_status":
        inner = empty("obduck.ctl.GetStatusCommand")
        number = 10
    elif kind == "set_streaming":
        inner = scalar_message("obduck.ctl.SetStreamingCommand", [(1, "enabled", "bool")], args)
        number = 11
    elif kind == "select_telemetry_plan":
        inner = scalar_message("obduck.ctl.SelectTelemetryPlanCommand", [(1, "plan_id", "uint")], args)
        number = 12
    elif kind == "get_log_status":
        inner = empty("obduck.ctl.GetLogStatusCommand")
        number = 16
    else:
        raise ValueError(kind)
    encoded = head.encoded + p.pb_message(number, inner.encoded)
    inner_text = inner.text.replace("\n", " ")
    text = head.text + "\n{0} {{{1}}}".format(kind, (" " + inner_text + " ") if inner_text else "")
    fields = dict(head.fields)
    fields[kind] = inner.fields
    return Body("obduck.ctl.CommandRequest", encoded, text, fields)


def runtime_command(deadline, expected, request):
    encoded = p.pb_uint(1, deadline) + p.pb_uint(2, expected) + p.pb_message(3, request.encoded)
    text = []
    if deadline:
        text.append(tx("deadline_uptime_us", deadline))
    if expected:
        text.append(tx("expected_state_revision", expected))
    text.append("request {{ {0} }}".format(request.text.replace("\n", " ")))
    return Body("obduck.admin.RuntimeCommand", encoded, "\n".join(text),
                {"deadline_uptime_us": deadline, "expected_state_revision": expected, "request": request.fields})


def runtime_result(result_values, report_values=None):
    result = scalar_message("obduck.ctl.CommandResult", COMMAND_RESULT_SCHEMA, result_values)
    encoded = p.pb_message(1, result.encoded)
    text = ["result {{ {0} }}".format(result.text.replace("\n", " "))]
    fields = {"result": result.fields}
    if report_values is not None:
        report = scalar_message("obduck.ctl.StatusReport", STATUS_REPORT_SCHEMA, report_values)
        encoded += p.pb_message(2, report.encoded)
        text.append("status {{ {0} }}".format(report.text.replace("\n", " ")))
        fields["status"] = report.fields
    return Body("obduck.admin.RuntimeResult", encoded, "\n".join(text), fields)


def management_request(challenge, boot, current, nxt, transaction, base, peer):
    return with_oneof("obduck.admin.ManagementRequest", MANAGEMENT_REQUEST_SCHEMA, {
        "challenge_id": challenge, "boot_nonce": boot, "current_revision": current, "next_revision": nxt,
        "transaction_id": transaction, "base_configuration_sha256": base}, 10, "install_manager_peer", peer)


def install_manager_peer(hub_id=HUB_ID, mac=HUB_MAC, address=HUB_ADDRESS, root=A_TO_C_ROOT):
    return scalar_message("obduck.admin.InstallManagerPeer", INSTALL_PEER_SCHEMA, {
        "hub_device_id": hub_id, "hub_mac": mac, "hub_logical_address": address, "a_to_c_pair_root": root})


def pb_decode(data):
    """Strict decode into {number: [value, ...]}; raises ValueError on a malformed encoding."""
    fields = {}
    index = 0

    def varint():
        nonlocal index
        shift = 0
        value = 0
        while True:
            if index >= len(data) or shift > 63:
                raise ValueError("truncated varint")
            byte = data[index]
            index += 1
            value |= (byte & 0x7F) << shift
            if not byte & 0x80:
                return value
            shift += 7

    while index < len(data):
        key = varint()
        number, wire = key >> 3, key & 7
        if number == 0:
            raise ValueError("field 0")
        if wire == 0:
            value = varint()
        elif wire == 2:
            length = varint()
            if index + length > len(data):
                raise ValueError("truncated bytes")
            value = data[index:index + length]
            index += length
        else:
            raise ValueError("unsupported wire type")
        fields.setdefault(number, []).append((wire, value))
    return fields


def field(fields, number, wire, default):
    values = fields.get(number)
    if not values:
        return default
    found_wire, value = values[-1]
    if found_wire != wire:
        raise ValueError("wrong wire type for field {0}".format(number))
    return value


def oneof(fields, numbers):
    present = [number for number in numbers if number in fields]
    if not present:
        return None, None
    number = present[-1]
    return number, pb_decode(field(fields, number, 2, b""))


# ---------------------------------------------------------------------------------------------
# Reference models
# ---------------------------------------------------------------------------------------------

def plain(status, detail):
    return {"answer": "plain_command_result", "status": status, "detail": detail,
            "result": {"request_id": 0, "status": STATUS[status], "detail_code": p.detail_code(detail), "state_revision": 0}}


class ChallengeTable:
    def __init__(self, draw):
        self.draw = draw
        self.outstanding = OrderedDict()
        self.issued_at = []

    def issue(self, now):
        recent = [moment for moment in self.issued_at if now - moment < 1_000_000]
        if len(recent) >= CHALLENGES_PER_SECOND:
            return None
        self.issued_at = recent + [now]
        challenge = self.draw()
        if len(self.outstanding) >= MAX_OUTSTANDING_CHALLENGES:
            self.outstanding.popitem(last=False)
        self.outstanding[challenge] = now + CHALLENGE_LIFETIME_US
        return challenge

    def consume(self, challenge):
        return self.outstanding.pop(challenge, None)


class Target:
    """What A and C share: the envelope gate and the challenge table."""

    def __init__(self, own_id, challenge_tag):
        self.own_id = own_id
        self.challenge_tag = challenge_tag
        self.challenge_counter = 0
        self.boot_nonce = None
        self.challenges = None

    def draw_challenge(self):
        self.challenge_counter += 1
        return challenge_id(self.challenge_tag, self.challenge_counter)

    def boot(self, nonce):
        self.boot_nonce = nonce
        self.challenges = ChallengeTable(self.draw_challenge)

    def gate(self, data, purposes):
        """Header checks, in order. Returns (fields, None) or (None, plain refusal)."""
        fields, refusal = parse_envelope(data)
        if refusal:
            return None, plain(*refusal)
        if fields["project_id"] != PROJECT_ID or fields["target_id"] != self.own_id:
            return None, plain("INVALID_ARGUMENT", "WRONG_TARGET")
        if fields["direction"] != DIRECTION["CONSOLE_TO_TARGET"]:
            return None, plain("INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        if fields["purpose"] not in purposes or fields["kind"] not in REQUEST_KINDS[fields["purpose"]]:
            return None, plain("UNSUPPORTED", "UNKNOWN_MESSAGE_TYPE")
        return fields, None


def sealed_answer(kind, body, status=None, detail=None):
    answer = {"answer": "sealed", "kind": kind, "body": body.fields}
    if status == "OK" and detail != "NONE":
        p.die("every OK answer carries detail NONE (D-090 part 3, D-098)")
    if status is not None:
        answer["status"] = status
        answer["detail"] = detail
    return answer


class Hub(Target):
    def __init__(self):
        super().__init__(HUB_ID, "class10")
        self.active_revision = HUB_ACTIVE_REVISION
        self.members = [{"device_id": EXISTING_GAUGE_ID, "factory_mac": EXISTING_GAUGE_MAC, "logical_address": 0x20}]
        self.pending = None
        self.uptime = 0
        self.streaming = True
        self.logging = False
        self.state_revision = HUB_BOOT_STATE_REVISION
        self.cache = OrderedDict()

    def boot(self, nonce):
        super().boot(nonce)
        self.pending = None
        self.cache = OrderedDict()
        self.streaming = True
        self.logging = False
        self.state_revision = HUB_BOOT_STATE_REVISION

    def state(self):
        pending = None
        if self.pending:
            pending = {"transaction_id": self.pending["transaction_id"].hex(), "next_revision": self.pending["next_revision"]}
        return {"active_revision": self.active_revision, "pending": pending, "streaming": self.streaming,
                "state_revision": self.state_revision}

    def receive(self, data, now):
        self.uptime = now
        fields, refusal = self.gate(data, (PURPOSE["ROSTER"], PURPOSE["RUNTIME"]))
        if refusal:
            return refusal
        purpose = fields["purpose"]
        key = ADMIN_KEYS["roster_c2h"] if purpose == PURPOSE["ROSTER"] else ADMIN_KEYS["runtime_c2h"]
        body = p.aead_open(key, fields["nonce"], fields["aad"], fields["sealed"])
        if body is None:
            return plain("PERMISSION_DENIED", "ENVELOPE_AUTH_FAILED")
        if purpose == PURPOSE["ROSTER"]:
            if fields["kind"] == ROSTER_KINDS["ADMIN_CHALLENGE_REQUEST"]:
                return self.challenge(now)
            return self.roster(body, now)
        return self.runtime(body, now)

    def challenge(self, now):
        challenge = self.challenges.issue(now)
        if challenge is None:
            return {"answer": "none", "note": "a fifth challenge request within 1 s is dropped"}
        body = scalar_message("obduck.admin.AdminChallenge", CHALLENGE_SCHEMA, {
            "challenge_id": challenge, "boot_nonce": self.boot_nonce, "project_revision": self.active_revision,
            "uptime_us": now, "expires_uptime_us": now + CHALLENGE_LIFETIME_US})
        return sealed_answer(ROSTER_KINDS["ADMIN_CHALLENGE"], body)

    def roster_result(self, challenge, transaction, status, detail, already_applied=False):
        body = scalar_message("obduck.admin.RosterResult", ROSTER_RESULT_SCHEMA, {
            "challenge_id": challenge, "transaction_id": transaction, "status": STATUS[status],
            "detail_code": p.detail_code(detail), "project_revision": self.active_revision,
            "pending_revision": self.pending["next_revision"] if self.pending else 0,
            "already_applied": already_applied})
        return sealed_answer(ROSTER_KINDS["ROSTER_RESULT"], body, status, detail)

    def roster(self, body, now):
        try:
            decoded = pb_decode(body)
            challenge = field(decoded, 1, 2, b"")
            boot = field(decoded, 2, 2, b"")
            current = field(decoded, 3, 0, 0)
            nxt = field(decoded, 4, 0, 0)
            transaction = field(decoded, 5, 2, b"")
            expires = field(decoded, 6, 0, 0)
            op_number, op = oneof(decoded, (10, 11, 12, 13))
        except ValueError:
            return self.roster_result(b"", b"", "INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        challenge_expiry = self.challenges.consume(challenge)
        if challenge_expiry is None:
            return self.roster_result(challenge, transaction, "WRONG_STATE", "CHALLENGE_UNKNOWN")
        # From here the challenge is consumed, whatever the outcome.
        if boot != self.boot_nonce:
            return self.roster_result(challenge, transaction, "WRONG_STATE", "NONE")
        if now > challenge_expiry:
            return self.roster_result(challenge, transaction, "WRONG_STATE", "CHALLENGE_EXPIRED")
        if current != self.active_revision:
            return self.roster_result(challenge, transaction, "WRONG_STATE", "REVISION_CONFLICT")
        if nxt <= current:
            return self.roster_result(challenge, transaction, "WRONG_STATE", "ROLLBACK_REVISION")
        if expires <= now:
            return self.roster_result(challenge, transaction, "INVALID_ARGUMENT", "DEADLINE_EXPIRED")
        if expires > now + ROSTER_EXPIRY_MAX_US:
            return self.roster_result(challenge, transaction, "INVALID_ARGUMENT", "DEADLINE_TOO_FAR")
        if len(transaction) != 16 or transaction == bytes(16) or op_number is None:
            return self.roster_result(challenge, transaction, "INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        content = (current, nxt, op_number, tuple(sorted((k, tuple(v)) for k, v in op.items())))
        if op_number == 11:
            if self.pending and self.pending["transaction_id"] == transaction:
                self.pending = None
                return self.roster_result(challenge, transaction, "OK", "NONE")
            return self.roster_result(challenge, transaction, "OK", "NONE", already_applied=True)
        if self.pending and self.pending["transaction_id"] == transaction:
            if self.pending["content"] == content:
                self.pending["expires"] = expires
                return self.roster_result(challenge, transaction, "OK", "NONE", already_applied=True)
            return self.roster_result(challenge, transaction, "INVALID_ARGUMENT", "TRANSACTION_CONFLICT")
        if op_number == 10:
            problem = self.stage_member_problem(op)
            if problem:
                return self.roster_result(challenge, transaction, "INVALID_ARGUMENT", problem)
        else:
            raise ValueError("these scenarios stage and abort only")
        self.pending = {"transaction_id": transaction, "content": content, "next_revision": nxt, "expires": expires}
        return self.roster_result(challenge, transaction, "OK", "NONE")

    def stage_member_problem(self, op):
        device_id = field(op, 1, 2, b"")
        mac = field(op, 2, 2, b"")
        role = field(op, 3, 0, 0)
        root = field(op, 4, 2, b"")
        address = field(op, 5, 0, 0)
        configuration = field(op, 6, 2, b"")
        if (len(device_id) != 16 or device_id == bytes(16) or device_id == HUB_ID or len(mac) != 6 or mac == bytes(6)
                or mac[0] & 0x01 or role != DEVICE_ROLE["GAUGE"] or len(root) != 32 or root == bytes(32)
                or not GAUGE_ADDRESS_FIRST <= address <= GAUGE_ADDRESS_LAST or len(configuration) != 32):
            return "BUNDLE_CONTENT_INVALID"
        for member in self.members:
            if member["device_id"] == device_id or member["factory_mac"] == mac or member["logical_address"] == address:
                return "MEMBER_CONFLICT"
        return None

    def runtime_answer(self, request_id, status, detail, report=False):
        state_revision = self.state_revision if status == "OK" else 0
        report_values = None
        if report:
            report_values = {"project_id": PROJECT_ID, "hub_device_id": HUB_ID, "project_revision": self.active_revision,
                             "state_revision": self.state_revision, "boot_nonce": self.boot_nonce,
                             "streaming": self.streaming, "logging": self.logging,
                             "dictionary_sha256": DICTIONARY_SHA256, "uptime_us": self.uptime}
        body = runtime_result({"request_id": request_id, "status": STATUS[status], "detail_code": p.detail_code(detail),
                               "state_revision": state_revision}, report_values)
        return sealed_answer(RUNTIME_KINDS["RUNTIME_RESULT"], body, status, detail)

    def runtime(self, body, now):
        try:
            decoded = pb_decode(body)
            deadline = field(decoded, 1, 0, 0)
            expected = field(decoded, 2, 0, 0)
            request = pb_decode(field(decoded, 3, 2, b""))
            sender = field(request, 1, 2, b"")
            request_id = field(request, 2, 0, 0)
            revision = field(request, 3, 0, 0)
            boot = field(request, 4, 2, b"")
            command_number, command = oneof(request, (10, 11, 12, 13, 14, 15, 16))
        except ValueError:
            return self.runtime_answer(0, "INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        if len(sender) != 16 or sender == bytes(16):
            return self.runtime_answer(request_id, "PERMISSION_DENIED", "INVALID_IDENTIFIER")
        if command_number is None:
            return self.runtime_answer(request_id, "UNSUPPORTED", "UNKNOWN_MESSAGE_TYPE")
        if request_id == 0:
            return self.runtime_answer(0, "INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        if len(boot) != 16:
            return self.runtime_answer(request_id, "INVALID_ARGUMENT", "INVALID_IDENTIFIER")
        is_status = command_number == 10
        if not (is_status and boot == bytes(16)) and boot != self.boot_nonce:
            return self.runtime_answer(request_id, "WRONG_STATE", "NONE")
        if is_status:
            return self.runtime_answer(request_id, "OK", "NONE", report=True)
        if command_number == 16:
            # D-112: a read, answered at step 4 and never recorded. This Hub keeps no log (D-095).
            return self.runtime_answer(request_id, "UNSUPPORTED", "NOT_IMPLEMENTED_IN_THIS_BUILD")
        if now > deadline:
            return self.runtime_answer(request_id, "WRONG_STATE", "DEADLINE_EXPIRED")
        if deadline > now + RUNTIME_DEADLINE_MAX_US:
            return self.runtime_answer(request_id, "INVALID_ARGUMENT", "DEADLINE_TOO_FAR")
        cache_key = (sender, boot, request_id)
        if cache_key in self.cache:
            return self.cache[cache_key]
        if expected != self.state_revision:
            return self.runtime_answer(request_id, "WRONG_STATE", "STATE_REVISION_MISMATCH")
        if revision != self.active_revision:
            return self.runtime_answer(request_id, "WRONG_STATE", "NONE")
        if command_number == 11:
            enabled = bool(field(command, 1, 0, 0))
            if enabled != self.streaming:
                self.streaming = enabled
                self.state_revision += 1
        elif command_number == 12:
            if field(command, 1, 0, 0) != HUB_ACTIVE_PLAN:
                raise ValueError("these scenarios select the active plan only")
        else:
            raise ValueError("these scenarios do not log")
        answer = self.runtime_answer(request_id, "OK", "NONE")
        self.cache[cache_key] = answer
        while len(self.cache) > RESULT_CACHE_ENTRIES:
            self.cache.popitem(last=False)
        return answer


class Gauge(Target):
    def __init__(self):
        super().__init__(GAUGE_ID, "class11")
        self.active_revision = GAUGE_ACTIVE_REVISION
        self.configuration_sha256 = BASE_CONFIGURATION_SHA256
        self.manager_peer = None
        self.applied_transaction = None
        self.uptime = 0

    def state(self):
        return {"active_revision": self.active_revision,
                "manager_peer": self.manager_peer.hex() if self.manager_peer else None}

    def receive(self, data, now):
        self.uptime = now
        fields, refusal = self.gate(data, (PURPOSE["MANAGEMENT"],))
        if refusal:
            return refusal
        body = p.aead_open(MGMT_KEYS["mgmt_c2d"], fields["nonce"], fields["aad"], fields["sealed"])
        if body is None:
            return plain("PERMISSION_DENIED", "ENVELOPE_AUTH_FAILED")
        if fields["kind"] == MANAGEMENT_KINDS["MANAGEMENT_CHALLENGE_REQUEST"]:
            challenge = self.challenges.issue(now)
            if challenge is None:
                return {"answer": "none"}
            answer = scalar_message("obduck.admin.ManagementChallenge", CHALLENGE_SCHEMA, {
                "challenge_id": challenge, "boot_nonce": self.boot_nonce, "project_revision": self.active_revision,
                "uptime_us": now, "expires_uptime_us": now + CHALLENGE_LIFETIME_US})
            return sealed_answer(MANAGEMENT_KINDS["MANAGEMENT_CHALLENGE"], answer)
        return self.management(body, now)

    def result(self, challenge, transaction, status, detail, already_applied=False):
        body = scalar_message("obduck.admin.ManagementResult", MANAGEMENT_RESULT_SCHEMA, {
            "challenge_id": challenge, "transaction_id": transaction, "status": STATUS[status],
            "detail_code": p.detail_code(detail), "project_revision": self.active_revision,
            "already_applied": already_applied})
        return sealed_answer(MANAGEMENT_KINDS["MANAGEMENT_RESULT"], body, status, detail)

    def management(self, body, now):
        try:
            decoded = pb_decode(body)
            challenge = field(decoded, 1, 2, b"")
            boot = field(decoded, 2, 2, b"")
            current = field(decoded, 3, 0, 0)
            nxt = field(decoded, 4, 0, 0)
            transaction = field(decoded, 5, 2, b"")
            base = field(decoded, 6, 2, b"")
            op_number, op = oneof(decoded, (10,))
        except ValueError:
            return self.result(b"", b"", "INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        expiry = self.challenges.consume(challenge)
        if expiry is None:
            return self.result(challenge, transaction, "WRONG_STATE", "CHALLENGE_UNKNOWN")
        if boot != self.boot_nonce:
            return self.result(challenge, transaction, "WRONG_STATE", "NONE")
        if now > expiry:
            return self.result(challenge, transaction, "WRONG_STATE", "CHALLENGE_EXPIRED")
        if self.applied_transaction == transaction and nxt == self.active_revision:
            return self.result(challenge, transaction, "OK", "NONE", already_applied=True)
        if current != self.active_revision:
            return self.result(challenge, transaction, "WRONG_STATE", "REVISION_CONFLICT")
        if nxt <= current:
            return self.result(challenge, transaction, "WRONG_STATE", "ROLLBACK_REVISION")
        if self.manager_peer is not None or base != self.configuration_sha256:
            return self.result(challenge, transaction, "WRONG_STATE", "BASE_CONFIGURATION_MISMATCH")
        if len(transaction) != 16 or transaction == bytes(16) or op_number is None:
            return self.result(challenge, transaction, "INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        hub_id = field(op, 1, 2, b"")
        mac = field(op, 2, 2, b"")
        address = field(op, 3, 0, 0)
        root = field(op, 4, 2, b"")
        if (len(hub_id) != 16 or hub_id == bytes(16) or hub_id == GAUGE_ID or len(mac) != 6 or mac == bytes(6)
                or mac[0] & 0x01 or address != HUB_ADDRESS or len(root) != 32 or root == bytes(32)):
            return self.result(challenge, transaction, "INVALID_ARGUMENT", "BUNDLE_CONTENT_INVALID")
        self.manager_peer = hub_id
        self.active_revision = nxt
        self.applied_transaction = transaction
        return self.result(challenge, transaction, "OK", "NONE")


# ---------------------------------------------------------------------------------------------
# Scenario assembly
# ---------------------------------------------------------------------------------------------

class Scenario:
    def __init__(self, name, description, target):
        self.name = name
        self.description = description
        self.target = target
        self.steps = []
        self.counter = 0

    def boot(self, nonce):
        self.target.boot(nonce)
        self.steps.append({"op": "boot", "boot_nonce_hex": nonce.hex()})

    def send(self, label, data, at_us, built=None, note=None, one_of=None):
        answer = self.target.receive(data, at_us)
        step = {"op": "request", "step": label, "uptime_us": at_us, "envelope_hex": data.hex()}
        if built:
            step.update(built)
        step["expect"] = answer if one_of is None else {"one_of": one_of}
        step["state_after"] = self.target.state()
        if note:
            step["note"] = note
        self.steps.append(step)
        return answer

    def document(self):
        return {"name": self.name, "description": self.description, "steps": self.steps}


def build_request(key_name, key, purpose, kind, body, tag, target_id, project_id=PROJECT_ID, direction=DIRECTION["CONSOLE_TO_TARGET"], **overrides):
    nonce = nonce_for(tag)
    data = seal_envelope(key, purpose, direction, kind, project_id, target_id, nonce, body.encoded, **overrides)
    built = {"sealed_with": key_name, "purpose": purpose, "direction": direction, "kind": kind,
             "nonce_hex": nonce.hex(), "body": body.describe()}
    return data, built


def admin_request(kind, body, tag, key_name="roster_c2h", **kwargs):
    purpose = PURPOSE["RUNTIME"] if kind == "runtime" else PURPOSE["ROSTER"]
    kind_value = {"challenge_request": ROSTER_KINDS["ADMIN_CHALLENGE_REQUEST"], "roster": ROSTER_KINDS["ROSTER_REQUEST"],
                  "runtime": RUNTIME_KINDS["RUNTIME_COMMAND"]}[kind]
    key = kwargs.pop("key", None) or ADMIN_KEYS[key_name]
    purpose = kwargs.pop("purpose", purpose)
    kind_value = kwargs.pop("kind_value", kind_value)
    target = kwargs.pop("target_id", HUB_ID)
    return build_request(key_name, key, purpose, kind_value, body, tag, target, **kwargs)


def challenge_of(answer):
    return bytes.fromhex(answer["body"]["challenge_id"])


def stage(scenario, label, at, tag, challenge, member=None, current=HUB_ACTIVE_REVISION, nxt=HUB_ACTIVE_REVISION + 1,
          transaction=TRANSACTION_1, expires_after=300_000_000, boot=None, note=None, **kwargs):
    body = roster_request(challenge, boot or scenario.target.boot_nonce, current, nxt, transaction, at + expires_after,
                          "stage_member", member or stage_member())
    data, built = admin_request("roster", body, tag, **kwargs)
    return scenario.send(label, data, at, built, note=note), data


def ask_challenge(scenario, label, at, tag, **kwargs):
    data, built = admin_request("challenge_request", empty("obduck.admin.AdminChallengeRequest"), tag, **kwargs)
    return scenario.send(label, data, at, built)


def roster_scenarios():
    out = []

    s = Scenario("stage_member_and_its_replays", "A challenge, then StageMember: OK, pending revision 8. The identical envelope replayed: CHALLENGE_UNKNOWN, and nothing changes. A re-stage of the same transaction and content under a fresh challenge: OK / NONE with already_applied, and no other change. The same transaction with other content: TRANSACTION_CONFLICT. After a Hub reboot the old envelope finds no challenge, and the pending record is gone.", Hub())
    s.boot(HUB_BOOT_1)
    c1 = challenge_of(ask_challenge(s, "challenge_1", 1_000_000, "r1-cr1"))
    _, first = stage(s, "stage_member", 2_000_000, "r1-st1", c1)
    s.send("stage_member_replayed", first, 2_500_000, note="B replays the exact bytes. The challenge was consumed.")
    c2 = challenge_of(ask_challenge(s, "challenge_2", 3_000_000, "r1-cr2"))
    stage(s, "restage_identical", 4_000_000, "r1-st2", c2, note="Same transaction and content, new challenge, new expiry: OK / NONE with already_applied, nothing else changes. This is how the Console settles a lost answer or a plain refusal (D-098).")
    c3 = challenge_of(ask_challenge(s, "challenge_3", 5_000_000, "r1-cr3"))
    stage(s, "same_transaction_other_content", 6_000_000, "r1-st3", c3, member=stage_member(address=0x22))
    s.boot(HUB_BOOT_2)
    s.send("stage_member_replayed_after_reboot", first, 1_000_000, note="Challenges live in RAM only, and a pending record holds only within the boot that staged it.")
    out.append(s.document())

    s = Scenario("each_check_after_the_tag_consumes_the_challenge", "From the challenge lookup on, a refused request consumes its challenge: an expired challenge, another boot's nonce, a wrong current revision, a next revision not above the current one, and an expiry too far ahead. Each is then refused again as CHALLENGE_UNKNOWN.", Hub())
    s.boot(HUB_BOOT_1)
    c = challenge_of(ask_challenge(s, "challenge_for_expiry", 1_000_000, "r2-cr1"))
    _, late = stage(s, "challenge_expired", 1_000_000 + CHALLENGE_LIFETIME_US + 1, "r2-st1", c)
    s.send("expired_challenge_is_consumed", late, 1_000_000 + CHALLENGE_LIFETIME_US + 2)
    c = challenge_of(ask_challenge(s, "challenge_for_boot", 70_000_000, "r2-cr2"))
    stage(s, "boot_nonce_of_another_boot", 70_500_000, "r2-st2", c, boot=HUB_BOOT_2)
    c = challenge_of(ask_challenge(s, "challenge_for_revision", 71_000_000, "r2-cr3"))
    _, wrong_revision = stage(s, "current_revision_conflict", 71_500_000, "r2-st3", c, current=6, nxt=8)
    s.send("conflicting_revision_is_consumed", wrong_revision, 71_600_000)
    c = challenge_of(ask_challenge(s, "challenge_for_rollback", 72_000_000, "r2-cr4"))
    stage(s, "next_revision_not_above_current", 72_500_000, "r2-st4", c, nxt=HUB_ACTIVE_REVISION)
    c = challenge_of(ask_challenge(s, "challenge_for_far_expiry", 73_000_000, "r2-cr5"))
    stage(s, "expiry_more_than_600_s_ahead", 73_500_000, "r2-st5", c, expires_after=ROSTER_EXPIRY_MAX_US + 1)
    out.append(s.document())

    s = Scenario("refusals_before_the_envelope_opens_consume_nothing", "Wrong key, tampered bytes, another project or target, a reflected direction and an unknown kind are refused with a plain CommandResult before anything is decrypted or consumed. The challenge then still works.", Hub())
    s.boot(HUB_BOOT_1)
    c = challenge_of(ask_challenge(s, "challenge", 1_000_000, "r3-cr1"))
    stage(s, "sealed_with_the_runtime_key", 1_100_000, "r3-k1", c, key_name="runtime_c2h")
    stage(s, "sealed_with_a_key_the_bridge_holds", 1_200_000, "r3-k2", c, key_name="bridge_key", key=B_HELD_KEY)
    body = roster_request(c, HUB_BOOT_1, 7, 8, TRANSACTION_1, 301_300_000, "stage_member", stage_member())
    good, built = admin_request("roster", body, "r3-t")
    for label, offset in (("tampered_header_byte", 45), ("tampered_ciphertext_byte", HEADER_BYTES + 10), ("tampered_tag_byte", len(good) - 1)):
        bad = bytearray(good)
        bad[offset] ^= 0x04
        s.send(label, bytes(bad), 1_300_000, dict(built, tampered_offset=offset, tampered_xor=0x04))
    stage(s, "another_project", 1_400_000, "r3-p", c, project_id=OTHER_PROJECT_ID)
    stage(s, "another_target", 1_400_000, "r3-g", c, target_id=GAUGE_ID)
    stage(s, "direction_target_to_console", 1_500_000, "r3-d", c, direction=DIRECTION["TARGET_TO_CONSOLE"],
          note="A reflected answer is refused by direction before decryption; it is also sealed under the other direction's key.")
    stage(s, "answer_kind_as_a_request", 1_500_000, "r3-kind", c, kind_value=ROSTER_KINDS["ROSTER_RESULT"])
    stage(s, "management_purpose_at_the_hub", 1_500_000, "r3-purpose", c, purpose=PURPOSE["MANAGEMENT"], kind_value=MANAGEMENT_KINDS["MANAGEMENT_REQUEST"])
    stage(s, "major_2", 1_500_000, "r3-major", c, major=2)
    s.send("valid_request_with_the_same_challenge", good, 1_600_000, built, note="Nothing above consumed the challenge.")
    out.append(s.document())

    s = Scenario("transactions_and_content", "A second transaction replaces an unknown pending one (D-088). Conflicting members, invalid content, a malformed body, and AbortTransaction twice: the second finds nothing pending and is OK with already_applied.", Hub())
    s.boot(HUB_BOOT_1)
    c = challenge_of(ask_challenge(s, "challenge_1", 1_000_000, "r4-cr1"))
    stage(s, "stage_transaction_1", 1_100_000, "r4-st1", c)
    c = challenge_of(ask_challenge(s, "challenge_2", 2_000_000, "r4-cr2"))
    stage(s, "stage_transaction_2_replaces_it", 2_100_000, "r4-st2", c, transaction=TRANSACTION_2,
          member=stage_member(device_id=OTHER_GAUGE_ID, mac=bytes.fromhex("7cdfa1112233"), address=0x22))
    c = challenge_of(ask_challenge(s, "challenge_3", 3_000_000, "r4-cr3"))
    stage(s, "mac_of_an_existing_member", 3_100_000, "r4-st3", c, member=stage_member(mac=EXISTING_GAUGE_MAC))
    c = challenge_of(ask_challenge(s, "challenge_4", 4_000_000, "r4-cr4"))
    stage(s, "address_of_an_existing_member", 4_100_000, "r4-st4", c, member=stage_member(address=0x20))
    c = challenge_of(ask_challenge(s, "challenge_5", 5_000_000, "r4-cr5"))
    stage(s, "zero_pair_root", 5_100_000, "r4-st5", c, member=stage_member(root=bytes(32)))
    c = challenge_of(ask_challenge(s, "challenge_6", 6_000_000, "r4-cr6"))
    stage(s, "multicast_mac", 6_100_000, "r4-st6", c, member=stage_member(mac=bytes.fromhex("01005e000001")))
    c = challenge_of(ask_challenge(s, "challenge_7", 7_000_000, "r4-cr7"))
    stage(s, "address_outside_0x20_to_0x3f", 7_100_000, "r4-st7", c, member=stage_member(address=0x40))
    garbage = Body("(not protobuf)", b"\x0a\x10\x01", "", {"note": "a length-delimited field cut short"})
    data, built = admin_request("roster", garbage, "r4-garbage")
    s.send("malformed_body", data, 7_200_000, built, note="The body does not decode, so no challenge can be named or consumed.")
    c = challenge_of(ask_challenge(s, "challenge_8", 8_000_000, "r4-cr8"))
    body = roster_request(c, HUB_BOOT_1, 7, 8, TRANSACTION_2, 308_000_000, "abort_transaction", empty("obduck.admin.AbortTransaction"))
    data, built = admin_request("roster", body, "r4-abort")
    s.send("abort_transaction_2", data, 8_100_000, built)
    c = challenge_of(ask_challenge(s, "challenge_9", 9_000_000, "r4-cr9"))
    body = roster_request(c, HUB_BOOT_1, 7, 8, TRANSACTION_2, 309_000_000, "abort_transaction", empty("obduck.admin.AbortTransaction"))
    data, built = admin_request("roster", body, "r4-abort-again")
    s.send("abort_transaction_2_again", data, 9_100_000, built,
           note="Nothing of this transaction is pending: OK / NONE with already_applied (D-098).")
    out.append(s.document())

    s = Scenario("challenges_are_bounded", "At most four challenges are outstanding, and a fifth evicts the oldest. A issues at most four in any second and drops the rest.", Hub())
    s.boot(HUB_BOOT_1)
    issued = []
    for index in range(5):
        issued.append(challenge_of(ask_challenge(s, "challenge_{0}".format(index + 1), 1_000_000 + index * 300_000, "r5-cr{0}".format(index))))
    stage(s, "oldest_challenge_was_evicted", 3_000_000, "r5-st1", issued[0])
    stage(s, "newest_challenge_works", 3_100_000, "r5-st2", issued[4])
    for index in range(5):
        ask_challenge(s, "burst_{0}".format(index + 1), 10_000_000 + index * 100_000, "r5-burst{0}".format(index))
    out.append(s.document())
    return out


def runtime_send(s, label, at, tag, request, deadline, expected, key_name="runtime_c2h", note=None, one_of=None, **kwargs):
    body = runtime_command(deadline, expected, request)
    data, built = admin_request("runtime", body, tag, key_name=key_name, **kwargs)
    return s.send(label, data, at, built, note=note, one_of=one_of), data, built


def runtime_scenarios():
    out = []
    s = Scenario("runtime_commands", "GetStatus with a zero nonce returns a StatusReport with the Hub's uptime. SetStreaming moves the state revision. A replay inside the deadline, exact or re-sealed by the Console with a fresh nonce, gets the recorded result. After the deadline it is DEADLINE_EXPIRED. A deadline more than 30 s ahead is DEADLINE_TOO_FAR.", Hub())
    s.boot(HUB_BOOT_1)
    runtime_send(s, "get_status_zero_nonce", 1_000_000, "rt1-gs", command_request(0x11111111, "get_status", {}, boot=bytes(16)), 0, 0)
    stop = command_request(0x22222222, "set_streaming", {"enabled": False})
    _, stop_envelope, _ = runtime_send(s, "stop_streaming", 2_000_000, "rt1-stop", stop, 12_000_000, 4)
    s.send("stop_streaming_replayed_by_b", stop_envelope, 2_100_000)
    runtime_send(s, "stop_streaming_retried_with_a_fresh_nonce", 2_200_000, "rt1-stop-retry", stop, 12_000_000, 4)
    s.send("stop_streaming_at_its_deadline", stop_envelope, 12_000_000, note="Uptime equal to the deadline is accepted: the result is the recorded one.")
    s.send("stop_streaming_after_its_deadline", stop_envelope, 12_000_001)
    runtime_send(s, "deadline_30_s_and_1_us_ahead", 13_000_000, "rt1-far",
                 command_request(0x33333333, "set_streaming", {"enabled": True}), 13_000_000 + RUNTIME_DEADLINE_MAX_US + 1, 5)
    runtime_send(s, "deadline_exactly_30_s_ahead", 13_100_000, "rt1-30s",
                 command_request(0x33333334, "set_streaming", {"enabled": True}), 13_100_000 + RUNTIME_DEADLINE_MAX_US, 5)
    out.append(s.document())

    s = Scenario("the_state_revision_closes_the_replay_undo_window", "SetStreaming{false} then SetStreaming{true} inside one deadline, then sixteen recorded fillers that change nothing. B replays the first command inside its deadline. A cache that kept its entry answers with the recorded result and runs nothing; one that evicted it refuses STATE_REVISION_MISMATCH. Either way streaming stays on: without the precondition the replay would stop it again.", Hub())
    s.boot(HUB_BOOT_1)
    _, first, _ = runtime_send(s, "stop_streaming", 1_000_000, "rt2-stop", command_request(0x44444444, "set_streaming", {"enabled": False}), 11_000_000, 4)
    runtime_send(s, "start_streaming", 1_100_000, "rt2-start", command_request(0x55555555, "set_streaming", {"enabled": True}), 11_100_000, 5)
    for index in range(RESULT_CACHE_ENTRIES):
        runtime_send(s, "filler_{0:02d}".format(index + 1), 1_200_000 + index * 10_000, "rt2-f{0}".format(index),
                     command_request(0x66660000 + index, "select_telemetry_plan", {"plan_id": HUB_ACTIVE_PLAN}), 11_200_000, 6)
    hub = s.target
    recorded = hub.cache.get((CONSOLE_ID, HUB_BOOT_1, 0x44444444))
    mismatch = hub.runtime_answer(0x44444444, "WRONG_STATE", "STATE_REVISION_MISMATCH")
    reference_recorded = {"answer": "sealed", "kind": RUNTIME_KINDS["RUNTIME_RESULT"], "status": "OK", "detail": "NONE",
                          "body": {"result": {"request_id": 0x44444444, "status": 0, "detail_code": 0, "state_revision": 5}}}
    if recorded is not None:
        p.die("the reference cache should have evicted the first command")
    s.send("stop_streaming_replayed_after_eviction", first, 2_000_000, one_of=[mismatch, reference_recorded],
           note="state_after must hold either way: streaming on, state revision 6.")
    out.append(s.document())

    s = Scenario("runtime_refusals", "Wrong authority is refused before the envelope opens. Inside it, the sender, the command, the request ID and the boot nonce are checked in that order, as for a radio CommandRequest (D-083). After a reboot an old envelope's deadline would look current on the new uptime clock, so the boot nonce, checked first, refuses it.", Hub())
    s.boot(HUB_BOOT_1)
    start = command_request(0x77777777, "set_streaming", {"enabled": False})
    runtime_send(s, "sealed_with_the_roster_key", 1_000_000, "rt3-k1", start, 11_000_000, 4, key_name="roster_c2h",
                 purpose=PURPOSE["RUNTIME"], kind_value=RUNTIME_KINDS["RUNTIME_COMMAND"])
    runtime_send(s, "sealed_with_a_key_the_bridge_holds", 1_000_000, "rt3-k2", start, 11_000_000, 4, key_name="bridge_key", key=B_HELD_KEY)
    runtime_send(s, "zero_sender_id", 1_100_000, "rt3-s", command_request(0x77777778, "set_streaming", {"enabled": False}, sender=bytes(16)), 11_000_000, 4)
    runtime_send(s, "no_command", 1_200_000, "rt3-c", command_request(0x77777779, None, {}), 11_000_000, 4)
    runtime_send(s, "zero_request_id", 1_300_000, "rt3-r", command_request(0, "set_streaming", {"enabled": False}), 11_000_000, 4)
    runtime_send(s, "zero_nonce_mutation", 1_400_000, "rt3-z", command_request(0x7777777a, "set_streaming", {"enabled": False}, boot=bytes(16)), 11_000_000, 4)
    runtime_send(s, "stale_project_revision", 1_500_000, "rt3-pr", command_request(0x7777777b, "set_streaming", {"enabled": False}, revision=6), 11_000_000, 4)
    _, accepted, _ = runtime_send(s, "accepted", 1_600_000, "rt3-ok", start, 11_000_000, 4)
    s.boot(HUB_BOOT_2)
    s.send("replayed_after_reboot", accepted, 2_000_000)
    out.append(s.document())

    s = Scenario("get_log_status_is_a_read", "GetLogStatus carries deadline 0 and is answered at step 4, as GetStatus is: neither deadline-checked nor recorded, and before the state and project revisions (D-112). Unlike GetStatus it needs the current boot nonce, so the zero wildcard and an old boot's nonce are refused. This Hub keeps no log, so its answer is UNSUPPORTED / NOT_IMPLEMENTED_IN_THIS_BUILD, sealed.", Hub())
    s.boot(HUB_BOOT_1)
    log = command_request(0x88888888, "get_log_status", {})
    _, asked, _ = runtime_send(s, "deadline_zero", 1_000_000, "rt4-ls", log, 0, 4)
    s.send("asked_again", asked, 1_100_000, note="Not recorded: the same request is answered again, by the same step.")
    runtime_send(s, "another_state_revision", 1_200_000, "rt4-sr", command_request(0x88888889, "get_log_status", {}), 0, 9)
    runtime_send(s, "another_project_revision", 1_300_000, "rt4-pr", command_request(0x8888888a, "get_log_status", {}, revision=6), 0, 4)
    runtime_send(s, "zero_nonce", 1_400_000, "rt4-z", command_request(0x8888888b, "get_log_status", {}, boot=bytes(16)), 0, 4)
    s.boot(HUB_BOOT_2)
    s.send("old_boot_nonce", asked, 2_000_000)
    out.append(s.document())
    return out


def management_scenarios():
    out = []

    def mgmt_request(kind_name, body, tag, key_name="mgmt_c2d", key=None, target_id=GAUGE_ID, **kwargs):
        kind = MANAGEMENT_KINDS[kind_name]
        return build_request(key_name, key or MGMT_KEYS[key_name], PURPOSE["MANAGEMENT"], kind, body, tag, target_id, **kwargs)

    def ask(s, label, at, tag):
        data, built = mgmt_request("MANAGEMENT_CHALLENGE_REQUEST", empty("obduck.admin.ManagementChallengeRequest"), tag)
        return challenge_of(s.send(label, data, at, built))

    def install(s, label, at, tag, challenge, current=GAUGE_ACTIVE_REVISION, nxt=GAUGE_ACTIVE_REVISION + 1, base=BASE_CONFIGURATION_SHA256,
                boot=None, transaction=TRANSACTION_1, note=None, **kwargs):
        body = management_request(challenge, boot or s.target.boot_nonce, current, nxt, transaction, base, install_manager_peer())
        data, built = mgmt_request("MANAGEMENT_REQUEST", body, tag, **kwargs)
        return s.send(label, data, at, built, note=note), data

    s = Scenario("install_manager_peer", "A waiting Gauge issues a challenge, then accepts InstallManagerPeer: it writes its inactive slot, activates revision 4 and joins. The same envelope replayed: CHALLENGE_UNKNOWN. The same transaction under a fresh challenge: OK / NONE with already_applied, which is how the Console settles a lost answer or a plain refusal (D-098). After the Gauge reboots, the old envelope finds no challenge.", Gauge())
    s.boot(GAUGE_BOOT_1)
    c = ask(s, "challenge", 1_000_000, "m1-cr1")
    _, first = install(s, "install_manager_peer", 2_000_000, "m1-in1", c)
    s.send("replayed", first, 2_100_000)
    c = ask(s, "challenge_2", 3_000_000, "m1-cr2")
    install(s, "same_transaction_again", 3_100_000, "m1-in2", c, current=GAUGE_ACTIVE_REVISION, nxt=GAUGE_ACTIVE_REVISION + 1)
    s.boot(GAUGE_BOOT_2)
    s.send("replayed_after_reboot", first, 1_000_000)
    out.append(s.document())

    s = Scenario("management_refusals", "Wrong device, wrong project, a key derived for another device, a tampered byte, a stale revision, a base configuration that is not the Gauge's, another boot's nonce and an expired challenge.", Gauge())
    s.boot(GAUGE_BOOT_1)
    c = ask(s, "challenge", 1_000_000, "m2-cr1")
    install(s, "another_device_target_id", 1_100_000, "m2-t", c, target_id=OTHER_GAUGE_ID)
    install(s, "another_project", 1_100_000, "m2-p", c, project_id=OTHER_PROJECT_ID)
    install(s, "key_of_another_device", 1_200_000, "m2-k", c, key_name="mgmt_c2d_of_another_device",
            key=management_keys(root=OTHER_DEVICE_MANAGEMENT_ROOT, device_id=OTHER_GAUGE_ID)["mgmt_c2d"])
    body = management_request(c, GAUGE_BOOT_1, 3, 4, TRANSACTION_1, BASE_CONFIGURATION_SHA256, install_manager_peer())
    good, built = mgmt_request("MANAGEMENT_REQUEST", body, "m2-good")
    bad = bytearray(good)
    bad[HEADER_BYTES + 3] ^= 0x10
    s.send("tampered_ciphertext_byte", bytes(bad), 1_300_000, dict(built, tampered_offset=HEADER_BYTES + 3, tampered_xor=0x10))
    install(s, "stale_revision", 1_400_000, "m2-r", c, current=2, nxt=3)
    c = ask(s, "challenge_2", 2_000_000, "m2-cr2")
    install(s, "next_revision_not_above_current", 2_100_000, "m2-n", c, nxt=GAUGE_ACTIVE_REVISION)
    c = ask(s, "challenge_3", 3_000_000, "m2-cr3")
    install(s, "base_configuration_mismatch", 3_100_000, "m2-b", c, base=CONFIGURATION_SHA256)
    c = ask(s, "challenge_4", 4_000_000, "m2-cr4")
    install(s, "boot_nonce_of_another_boot", 4_100_000, "m2-bt", c, boot=GAUGE_BOOT_2)
    c = ask(s, "challenge_5", 5_000_000, "m2-cr5")
    install(s, "challenge_expired", 5_000_000 + CHALLENGE_LIFETIME_US + 1, "m2-x", c)
    out.append(s.document())
    return out


# ---------------------------------------------------------------------------------------------
# Byte-exact envelopes
# ---------------------------------------------------------------------------------------------

def exact(name, key_name, key, purpose, direction, kind, target_id, body, note):
    nonce = nonce_for("exact/" + name)
    head = envelope_header(purpose, direction, kind, len(body.encoded), PROJECT_ID, target_id, nonce)
    sealed = p.aead_seal(key, nonce, head, body.encoded)
    return {
        "name": name,
        "note": note,
        "key": key_name,
        "purpose": purpose,
        "direction": direction,
        "kind": kind,
        "project_id_hex": PROJECT_ID.hex(),
        "target_id_hex": target_id.hex(),
        "nonce_hex": nonce.hex(),
        "header_hex": head.hex(),
        "body": body.describe(),
        "ciphertext_hex": sealed[:-16].hex(),
        "tag_hex": sealed[-16:].hex(),
        "envelope_hex": (head + sealed).hex(),
        "envelope_length": len(head) + len(sealed),
    }


def admin_exact():
    challenge = challenge_id("exact", 1)
    stage_body = roster_request(challenge, HUB_BOOT_1, 7, 8, TRANSACTION_1, 302_000_000, "stage_member", stage_member())
    report = {"project_id": PROJECT_ID, "hub_device_id": HUB_ID, "project_revision": 7, "state_revision": 5,
              "boot_nonce": HUB_BOOT_1, "streaming": False, "logging": False, "dictionary_sha256": DICTIONARY_SHA256,
              "uptime_us": 2_500_000}
    return [
        exact("admin_challenge_request", "roster_c2h", ADMIN_KEYS["roster_c2h"], PURPOSE["ROSTER"], DIRECTION["CONSOLE_TO_TARGET"],
              ROSTER_KINDS["ADMIN_CHALLENGE_REQUEST"], HUB_ID, empty("obduck.admin.AdminChallengeRequest"),
              "An empty body: the envelope is the 52-byte header and the 16-byte tag."),
        exact("admin_challenge", "roster_h2c", ADMIN_KEYS["roster_h2c"], PURPOSE["ROSTER"], DIRECTION["TARGET_TO_CONSOLE"],
              ROSTER_KINDS["ADMIN_CHALLENGE"], HUB_ID,
              scalar_message("obduck.admin.AdminChallenge", CHALLENGE_SCHEMA, {
                  "challenge_id": challenge, "boot_nonce": HUB_BOOT_1, "project_revision": 7,
                  "uptime_us": 1_000_000, "expires_uptime_us": 61_000_000}),
              "target_id is still A's: it names the target the exchange is with, in both directions."),
        exact("roster_request_stage_member", "roster_c2h", ADMIN_KEYS["roster_c2h"], PURPOSE["ROSTER"], DIRECTION["CONSOLE_TO_TARGET"],
              ROSTER_KINDS["ROSTER_REQUEST"], HUB_ID, stage_body, "StageMember for a Gauge at 0x21."),
        exact("roster_result_ok", "roster_h2c", ADMIN_KEYS["roster_h2c"], PURPOSE["ROSTER"], DIRECTION["TARGET_TO_CONSOLE"],
              ROSTER_KINDS["ROSTER_RESULT"], HUB_ID,
              scalar_message("obduck.admin.RosterResult", ROSTER_RESULT_SCHEMA, {
                  "challenge_id": challenge, "transaction_id": TRANSACTION_1, "status": 0, "detail_code": 0,
                  "project_revision": 7, "pending_revision": 8}), "OK: status and detail 0 are omitted."),
        exact("runtime_command_stop_streaming", "runtime_c2h", ADMIN_KEYS["runtime_c2h"], PURPOSE["RUNTIME"], DIRECTION["CONSOLE_TO_TARGET"],
              RUNTIME_KINDS["RUNTIME_COMMAND"], HUB_ID,
              runtime_command(12_000_000, 4, command_request(0x22222222, "set_streaming", {"enabled": False})),
              "The existing CommandRequest, unchanged, inside RuntimeCommand. enabled: false is omitted, so set_streaming is an empty message."),
        exact("runtime_result_with_status", "runtime_h2c", ADMIN_KEYS["runtime_h2c"], PURPOSE["RUNTIME"], DIRECTION["TARGET_TO_CONSOLE"],
              RUNTIME_KINDS["RUNTIME_RESULT"], HUB_ID,
              runtime_result({"request_id": 0x11111111, "status": 0, "state_revision": 5}, report),
              "GetStatus's answer: the CommandResult and the StatusReport."),
        exact("roster_result_already_applied", "roster_h2c", ADMIN_KEYS["roster_h2c"], PURPOSE["ROSTER"], DIRECTION["TARGET_TO_CONSOLE"],
              ROSTER_KINDS["ROSTER_RESULT"], HUB_ID,
              scalar_message("obduck.admin.RosterResult", ROSTER_RESULT_SCHEMA, {
                  "challenge_id": challenge_id("exact", 2), "transaction_id": TRANSACTION_1, "status": 0, "detail_code": 0,
                  "project_revision": 7, "pending_revision": 8, "already_applied": True}),
              "A re-stage of the staged transaction: OK, detail NONE omitted, already_applied (field 7) true (D-098)."),
    ]


def management_exact():
    challenge = challenge_id("exact-mgmt", 1)
    return [
        exact("management_challenge_request", "mgmt_c2d", MGMT_KEYS["mgmt_c2d"], PURPOSE["MANAGEMENT"], DIRECTION["CONSOLE_TO_TARGET"],
              MANAGEMENT_KINDS["MANAGEMENT_CHALLENGE_REQUEST"], GAUGE_ID, empty("obduck.admin.ManagementChallengeRequest"), "Empty body."),
        exact("management_challenge", "mgmt_d2c", MGMT_KEYS["mgmt_d2c"], PURPOSE["MANAGEMENT"], DIRECTION["TARGET_TO_CONSOLE"],
              MANAGEMENT_KINDS["MANAGEMENT_CHALLENGE"], GAUGE_ID,
              scalar_message("obduck.admin.ManagementChallenge", CHALLENGE_SCHEMA, {
                  "challenge_id": challenge, "boot_nonce": GAUGE_BOOT_1, "project_revision": 3,
                  "uptime_us": 1_000_000, "expires_uptime_us": 61_000_000}), "C's own boot nonce and uptime."),
        exact("management_request_install_manager_peer", "mgmt_c2d", MGMT_KEYS["mgmt_c2d"], PURPOSE["MANAGEMENT"], DIRECTION["CONSOLE_TO_TARGET"],
              MANAGEMENT_KINDS["MANAGEMENT_REQUEST"], GAUGE_ID,
              management_request(challenge, GAUGE_BOOT_1, 3, 4, TRANSACTION_1, BASE_CONFIGURATION_SHA256, install_manager_peer()),
              "A's identity, MAC, logical address 0x01 and the A-to-C root."),
        exact("management_result_ok", "mgmt_d2c", MGMT_KEYS["mgmt_d2c"], PURPOSE["MANAGEMENT"], DIRECTION["TARGET_TO_CONSOLE"],
              MANAGEMENT_KINDS["MANAGEMENT_RESULT"], GAUGE_ID,
              scalar_message("obduck.admin.ManagementResult", MANAGEMENT_RESULT_SCHEMA, {
                  "challenge_id": challenge, "transaction_id": TRANSACTION_1, "status": 0, "detail_code": 0,
                  "project_revision": 4}), "OK at the new revision."),
        exact("management_result_already_applied", "mgmt_d2c", MGMT_KEYS["mgmt_d2c"], PURPOSE["MANAGEMENT"], DIRECTION["TARGET_TO_CONSOLE"],
              MANAGEMENT_KINDS["MANAGEMENT_RESULT"], GAUGE_ID,
              scalar_message("obduck.admin.ManagementResult", MANAGEMENT_RESULT_SCHEMA, {
                  "challenge_id": challenge_id("exact-mgmt", 2), "transaction_id": TRANSACTION_1, "status": 0, "detail_code": 0,
                  "project_revision": 4, "already_applied": True}),
              "The same transaction again: OK, detail NONE omitted, already_applied (field 6) true (D-098)."),
    ]


def keys_json(keys, inputs, labels):
    return {"inputs": inputs, "labels_ascii": labels,
            "expected": {name + "_hex": value.hex() for name, value in keys.items()}}


COMMON_RUN = {
    "envelopes": "Both ends: sealing body_hex with ChaCha20-Poly1305 under the named key, nonce_hex, and header_hex as the AAD gives ciphertext_hex and tag_hex, and header_hex || ciphertext || tag is envelope_hex. The Console encodes the console-to-target bodies byte for byte from `fields` and decodes the target-to-console ones; the firmware does the reverse. protoc_text reproduces body_hex with protoc --encode once schema/admin.proto exists.",
    "scenarios": "Firmware runs the target from a fresh state with each `boot` step's nonce and the fixture's state; its challenge IDs are drawn, in order, from SHA-256(ASCII \"obduck/<challenge_tag>/challenge/<n>\")[0:16] for n = 1, 2, ... across the whole scenario. Each request step delivers envelope_hex at the target uptime uptime_us. expect.answer is plain_command_result (a CommandResult outside any envelope, with the result fields shown), sealed (an envelope of `kind` under the target-to-console key of the request's purpose, whose decrypted body has the fields shown; its nonce is the target's own random draw and is not compared), or none. status and detail are names; constants.detail_codes gives each detail's number in docs/17's registry, and the answer's result or body carries that number as detail_code. Every OK answer carries detail NONE, and already_applied says when the request found its effect in place (D-098). one_of lists acceptable answers. state_after is compared with the target's state after the step. Console TypeScript re-seals every step that has `body` and sealed_with naming its own key, and must produce envelope_hex.",
    "console_outcome": "How the Console reads an answer (D-098): a sealed answer is the outcome its status and detail name. A plain_command_result is unauthenticated, since B could forge it in place of a dropped sealed OK, so the Console reads it, like none, as an unknown outcome until a sealed answer settles it: a sealed GetStatus for a runtime command, or the same request resent under a fresh challenge for a roster or management request, which a target that applied it answers OK with already_applied.",
}


def build():
    admin = {
        "spec": "OBDuck wire-format class 10: V1 administrator and runtime envelopes v1",
        "wire_format_class": 10,
        "source": "docs/14-wire-format.md § V1 end-to-end envelopes — frozen; docs/16-v1-wireless-provisioning.md § 3; D-097, D-098",
        "generated_by": "tools/vectors/gen_envelopes_v1.py (run with --check to compare; tools/tests/test_v1_vectors.py recomputes every key, header, ciphertext and tag with cryptography)",
        "key_material_warning": "Every key and identifier here is a public test pattern. None may appear in a product image (D-060).",
        "how_to_run": COMMON_RUN,
        "constants": {
            "magic": MAGIC, "major": MAJOR, "minor": MINOR, "header_bytes": HEADER_BYTES, "tag_bytes": TAG_BYTES,
            "max_body_bytes": MAX_BODY_BYTES, "purposes": PURPOSE, "directions": DIRECTION,
            "roster_kinds": ROSTER_KINDS, "runtime_kinds": RUNTIME_KINDS,
            "challenge_lifetime_us": CHALLENGE_LIFETIME_US, "max_outstanding_challenges": MAX_OUTSTANDING_CHALLENGES,
            "challenges_per_second": CHALLENGES_PER_SECOND, "roster_expiry_max_us": ROSTER_EXPIRY_MAX_US,
            "runtime_deadline_max_us": RUNTIME_DEADLINE_MAX_US,
            "status_codes": STATUS, "detail_codes": p.V1_DETAIL_CODES,
        },
        "kdf": keys_json(ADMIN_KEYS, {"project_admin_key_hex": PROJECT_ADMIN_KEY.hex(), "project_id_hex": PROJECT_ID.hex(), "hub_id_hex": HUB_ID.hex()}, {
            "salt": "OBDuck/project-admin/salt/v1",
            "roster_c2h": "OBDuck/project-admin/roster/console-to-hub/v1",
            "roster_h2c": "OBDuck/project-admin/roster/hub-to-console/v1",
            "runtime_c2h": "OBDuck/project-admin/runtime/console-to-hub/v1",
            "runtime_h2c": "OBDuck/project-admin/runtime/hub-to-console/v1"}),
        "fixture": {
            "challenge_tag": "class10",
            "project_id_hex": PROJECT_ID.hex(), "hub_id_hex": HUB_ID.hex(), "console_id_hex": CONSOLE_ID.hex(),
            "active_project_revision": HUB_ACTIVE_REVISION, "boot_state_revision": HUB_BOOT_STATE_REVISION,
            "boot_streaming": True, "active_plan_id": HUB_ACTIVE_PLAN, "result_cache_entries": RESULT_CACHE_ENTRIES,
            "dictionary_sha256_hex": DICTIONARY_SHA256.hex(),
            "roster": [{"device_id_hex": EXISTING_GAUGE_ID.hex(), "factory_mac_hex": EXISTING_GAUGE_MAC.hex(), "logical_address": 0x20}],
            "bridge_key_hex": B_HELD_KEY.hex(),
            "note": "Every boot clears challenges, the result cache and any pending roster record, starts with streaming on at boot_state_revision, and keeps the active project revision and roster.",
        },
        "envelopes": admin_exact(),
        "roster_scenarios": roster_scenarios(),
        "runtime_scenarios": runtime_scenarios(),
    }
    management = {
        "spec": "OBDuck wire-format class 11: V1 device-management envelope v1",
        "wire_format_class": 11,
        "source": "docs/14-wire-format.md § V1 end-to-end envelopes — frozen; docs/16-v1-wireless-provisioning.md § Initial project and \"A connected last\"; D-097, D-098",
        "generated_by": "tools/vectors/gen_envelopes_v1.py (run with --check to compare; tools/tests/test_v1_vectors.py recomputes every key, header, ciphertext and tag with cryptography)",
        "key_material_warning": "Every key and identifier here is a public test pattern. None may appear in a product image (D-060).",
        "how_to_run": COMMON_RUN,
        "constants": {"magic": MAGIC, "major": MAJOR, "minor": MINOR, "header_bytes": HEADER_BYTES, "tag_bytes": TAG_BYTES,
                      "max_body_bytes": MAX_BODY_BYTES, "purposes": PURPOSE, "directions": DIRECTION,
                      "management_kinds": MANAGEMENT_KINDS, "challenge_lifetime_us": CHALLENGE_LIFETIME_US,
                      "status_codes": STATUS, "detail_codes": p.V1_DETAIL_CODES},
        "kdf": keys_json(MGMT_KEYS, {"device_management_root_hex": DEVICE_MANAGEMENT_ROOT.hex(), "project_id_hex": PROJECT_ID.hex(), "device_id_hex": GAUGE_ID.hex()}, {
            "salt": "OBDuck/device-management/salt/v1",
            "mgmt_c2d": "OBDuck/device-management/console-to-device/v1",
            "mgmt_d2c": "OBDuck/device-management/device-to-console/v1"}),
        "fixture": {
            "challenge_tag": "class11",
            "project_id_hex": PROJECT_ID.hex(), "gauge_id_hex": GAUGE_ID.hex(), "hub_id_hex": HUB_ID.hex(),
            "hub_mac_hex": HUB_MAC.hex(), "a_to_c_root_hex": A_TO_C_ROOT.hex(),
            "active_project_revision": GAUGE_ACTIVE_REVISION,
            "base_configuration_sha256_hex": BASE_CONFIGURATION_SHA256.hex(),
            "note": "The Gauge holds a partial configuration (no manager peer) at revision 3 whose manifest SHA-256 is base_configuration_sha256. Every boot clears challenges and draws the boot step's nonce; the active configuration persists.",
        },
        "envelopes": management_exact(),
        "scenarios": management_scenarios(),
    }
    return {ADMIN_FILE: admin, MANAGEMENT_FILE: management}


def main(argv=None):
    return p.main_for(build, [ADMIN_FILE, MANAGEMENT_FILE], argv)


if __name__ == "__main__":
    sys.exit(main())
