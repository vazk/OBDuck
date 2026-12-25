#!/usr/bin/env python3
"""Generate wire-format vector class 12, the V1 provisioning bootstrap (D-096).

    python3 tools/vectors/gen_bootstrap_v1.py           write schema/testvectors/provisioning_bootstrap_v1.json
    python3 tools/vectors/gen_bootstrap_v1.py --check   compare with the committed file

Everything is built from `14-wire-format.md` § *V1 provisioning bootstrap — frozen* with the
standard-library primitives in `primitives.py`: the SRP6a known answers as ESP-IDF's
`esp_srp.c` computes them, the key schedule, every frame byte, and the device's answers in each
scenario, which come from the reference responder model below. The model is the specification
written as code; `tools/tests/test_v1_vectors.py` recomputes the bytes independently.

Every key, code and random value here is a public test pattern (D-060).
"""

import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from vectors import primitives as p  # noqa: E402

FILE_NAME = "provisioning_bootstrap_v1.json"

MAGIC = 0xA8
MAJOR = 1
MINOR = 0
HEADER_BYTES = 16
FRAGMENT_BYTES = 234
MAX_FRAGMENTS = 10
MAX_MESSAGE_BYTES = FRAGMENT_BYTES * MAX_FRAGMENTS
FRAME_MAX_BYTES = HEADER_BYTES + FRAGMENT_BYTES
SUITE = 0x01
DEVICE_ROLE_GAUGE = 3

KINDS = {
    "DISCOVERY": 0x01,
    "PAKE_START": 0x10,
    "PAKE_CHALLENGE": 0x11,
    "PAKE_PROOF": 0x12,
    "PAKE_CONFIRM": 0x13,
    "PAKE_REJECT": 0x14,
    "SEALED": 0x20,
}
KIND_NAMES = {value: name for name, value in KINDS.items()}

REJECT_REASONS = {
    "WRONG_PROOF": 1,
    "LOCKED_OUT": 2,
    "UNSUPPORTED_SUITE": 3,
    "BAD_STATE": 4,
    "BAD_PUBLIC_VALUE": 5,
}

INNER_TYPES = {"ERROR": 0x00, "PRODUCT_RECORD": 0x01, "E2E_ENVELOPE": 0x02}
INNER_ERRORS = {"UNSUPPORTED_INNER_TYPE": 1, "MALFORMED_INNER": 2}

DIR_CONSOLE_TO_DEVICE = 0x01
DIR_DEVICE_TO_CONSOLE = 0x02

WINDOW_MS = 120000
TRANSACTION_MS = 300000
MAX_ATTEMPTS = 3
PAKE_START_PER_SECOND = 2

IDENTITY = b"OBDuck/pake/v1"
CODE = b"12345678"
WRONG_CODE = b"12345679"
SESSION_ID = bytes.fromhex("5b77d7b18b36fa91")
OTHER_SESSION_ID = bytes.fromhex("0123456789abcdef")
SALT_MAIN = bytes(range(0x10, 0x20))
SALT_LEADING_ZERO = bytes(range(0x00, 0x10))
A_SECRET = bytes(range(0x40, 0x60))
B_MAIN = bytes(range(0x60, 0x80))
HW_REV = b"waveshare-amoled-1.43"

TH_LABEL = "OBDuck/pake/transcript/v1"
C2D_LABEL = "OBDuck/pake/console-to-device/v1"
D2C_LABEL = "OBDuck/pake/device-to-console/v1"

CONSOLE_MAC = "02:00:00:00:00:c1"
OTHER_MAC = "02:00:00:00:00:c2"

# Counters at which the deterministic searches below succeed. The search starts here, so a
# --check run does not repeat it; the property is asserted either way.
B_SEARCH_START_383 = 48
B_SEARCH_START_S_ZERO = 1377


def derived_secret(tag, index):
    """A 32-byte public test exponent: SHA-256 of an ASCII tag and a counter."""
    return p.sha256("obduck/class12/{0}/{1}".format(tag, index).encode("ascii"))


# ---------------------------------------------------------------------------------------------
# SRP known answers
# ---------------------------------------------------------------------------------------------

def srp_case(name, description, salt, a_secret, b_secret, code=CODE):
    a = p.b2i(a_secret)
    b = p.b2i(b_secret)
    x = p.srp_x(IDENTITY, code, salt)
    v = pow(p.SRP_G, x, p.SRP_N)
    a_value = p.srp_client_public(a)
    b_value = p.srp_server_public(v, b)
    a_bytes = p.i2b(a_value, 384)
    b_padded = p.i2b(b_value, 384)
    b_min = p.i2b(b_value)
    u = p.srp_u(a_bytes, b_min)
    s_server = p.srp_server_secret(a_value, v, u, b)
    s_client = p.srp_client_secret(b_value, x, a, u)
    if s_server != s_client:
        p.die("SRP secret mismatch in case " + name)
    key = p.srp_session_key(s_server)
    m1 = p.srp_m1(IDENTITY, salt, a_bytes, b_min, key)
    m2 = p.srp_m2(a_bytes, m1, key)
    return {
        "name": name,
        "description": description,
        "code_ascii": code.decode("ascii"),
        "salt_hex": salt.hex(),
        "a_hex": a_secret.hex(),
        "b_hex": b_secret.hex(),
        "x_hex": p.i2b(x, 64).hex(),
        "verifier_min_hex": p.i2b(v).hex(),
        "A_hex": a_bytes.hex(),
        "B_hex": b_padded.hex(),
        "B_min_hex": b_min.hex(),
        "B_min_length": len(b_min),
        "u_hex": p.i2b(u, 64).hex(),
        "S_min_hex": p.i2b(s_server).hex(),
        "S_min_length": len(p.i2b(s_server)),
        "K_hex": key.hex(),
        "M1_hex": m1.hex(),
        "M2_hex": m2.hex(),
    }


def search_b(start, predicate):
    index = start
    while True:
        candidate = derived_secret("b-search", index)
        if predicate(candidate):
            return index, candidate
        index += 1


_MAIN_VERIFIER = p.srp_verifier(IDENTITY, CODE, SALT_MAIN)


def b_gives_383_byte_b(candidate):
    v = _MAIN_VERIFIER
    return len(p.i2b(p.srp_server_public(v, p.b2i(candidate)))) == 383


def b_gives_leading_zero_s(candidate):
    v = _MAIN_VERIFIER
    b_value = p.srp_server_public(v, p.b2i(candidate))
    if len(p.i2b(b_value)) != 384:
        return False
    a_bytes = p.i2b(p.srp_client_public(p.b2i(A_SECRET)), 384)
    u = p.srp_u(a_bytes, p.i2b(b_value))
    s = p.srp_server_secret(p.b2i(a_bytes), v, u, p.b2i(candidate))
    return len(p.i2b(s)) < 384


def build_srp():
    index_383, b_383 = search_b(B_SEARCH_START_383, b_gives_383_byte_b)
    index_s, b_s = search_b(B_SEARCH_START_S_ZERO, b_gives_leading_zero_s)
    if index_383 != B_SEARCH_START_383 or index_s != B_SEARCH_START_S_ZERO:
        p.die("update B_SEARCH_START_383={0} B_SEARCH_START_S_ZERO={1}".format(index_383, index_s))

    cases = [
        srp_case("main", "The reference handshake: a 16-byte salt with a nonzero first byte, B and S both 384 bytes.",
                 SALT_MAIN, A_SECRET, B_MAIN),
        srp_case("salt_leading_zero",
                 "The salt's first byte is 0x00. It is hashed as 16 bytes, never as an integer: x covers all 16, and M1 carries all 16.",
                 SALT_LEADING_ZERO, A_SECRET, B_MAIN),
        srp_case("b_min_383_bytes",
                 "B is below 2^3064, so its minimal form is 383 bytes. The wire carries 384 (left-padded), u pads it to 384, and M1 hashes the 383-byte B_min.",
                 SALT_MAIN, A_SECRET, b_383),
        srp_case("s_leading_zero",
                 "S is below 2^3064. K = SHA-512 of S at its minimal length, here " + "fewer than 384 bytes.",
                 SALT_MAIN, A_SECRET, b_s),
    ]
    for case in cases:
        if case["name"] == "b_min_383_bytes" and case["B_min_length"] != 383:
            p.die("b_min_383_bytes does not give a 383-byte B")
        if case["name"] == "s_leading_zero" and case["S_min_length"] >= 384:
            p.die("s_leading_zero does not give a short S")
    if cases[0]["B_min_length"] != 384 or cases[0]["S_min_length"] != 384:
        p.die("the main case must have a 384-byte B and S")

    main = cases[0]
    # The Console typed the wrong code: it computes x from that code, against C's real B.
    b_value = p.b2i(bytes.fromhex(main["B_hex"]))
    a = p.b2i(A_SECRET)
    a_bytes = bytes.fromhex(main["A_hex"])
    x_wrong = p.srp_x(IDENTITY, WRONG_CODE, SALT_MAIN)
    u = p.srp_u(a_bytes, p.i2b(b_value))
    key_wrong = p.srp_session_key(p.srp_client_secret(b_value, x_wrong, a, u))
    m1_wrong = p.srp_m1(IDENTITY, SALT_MAIN, a_bytes, p.i2b(b_value), key_wrong)

    anchor_salt = bytes.fromhex("036ee0c7bcb9eda84c9eac97d93decf4")
    anchor_identity = b"wifiprov"
    anchor_password = b"abcd1234"
    anchor_verifier = p.srp_verifier(anchor_identity, anchor_password, anchor_salt)
    anchor_b = derived_secret("anchor-b", 0)
    anchor_b_value = p.srp_server_public(anchor_verifier, p.b2i(anchor_b))

    return {
        "group": {
            "N_hex": p.i2b(p.SRP_N).hex(),
            "g": p.SRP_G,
            "hash": "SHA-512",
            "k_hex": p.i2b(p.srp_k(), 64).hex(),
            "identity_ascii": IDENTITY.decode("ascii"),
        },
        "cases": cases,
        "wrong_code": {
            "description": "The Console typed 12345679 against the main case. Its M1 is not C's, so esp_srp_exchange_proofs() fails and C answers PAKE_REJECT WRONG_PROOF.",
            "against_case": "main",
            "typed_code_ascii": WRONG_CODE.decode("ascii"),
            "M1_hex": m1_wrong.hex(),
        },
        "external_anchor": {
            "description": "ESP-IDF v5.5.5 components/protocomm/test_apps/main/test_srp.c publishes this salt and verifier for wifiprov/abcd1234. The verifier below equals it, which anchors x and v on Espressif's own test. esp_srp_srv_pubkey() with this salt and b drawn from its random source gives B_min.",
            "identity_ascii": anchor_identity.decode("ascii"),
            "password_ascii": anchor_password.decode("ascii"),
            "salt_hex": anchor_salt.hex(),
            "verifier_min_hex": p.i2b(anchor_verifier).hex(),
            "b_hex": anchor_b.hex(),
            "B_min_hex": p.i2b(anchor_b_value).hex(),
        },
        "code_draw": {
            "rule": "C draws a u32 from its CSPRNG, draws again while it is at least 4200000000, then reduces it mod 100000000 and writes eight decimal digits with leading zeros.",
            "cases": [
                {"u32": 0, "code_ascii": "00000000"},
                {"u32": 12345678, "code_ascii": "12345678"},
                {"u32": 100000000, "code_ascii": "00000000"},
                {"u32": 4199999999, "code_ascii": "99999999"},
                {"u32": 4200000000, "code_ascii": None},
                {"u32": 4294967295, "code_ascii": None},
            ],
        },
    }


# ---------------------------------------------------------------------------------------------
# Frames, fragmentation and the key schedule
# ---------------------------------------------------------------------------------------------

def header(kind, session_id, seq, frag_index, frag_total, major=MAJOR, minor=MINOR, magic=MAGIC):
    return struct.pack("<BBBB8sHBB", magic, major, minor, kind, session_id, seq, frag_index, frag_total)


def fragment(kind, session_id, seq, message, minor=MINOR, major=MAJOR):
    if not message or len(message) > MAX_MESSAGE_BYTES:
        raise ValueError("a message is 1 to 2340 bytes")
    total = (len(message) + FRAGMENT_BYTES - 1) // FRAGMENT_BYTES
    frames = []
    for index in range(total):
        chunk = message[index * FRAGMENT_BYTES:(index + 1) * FRAGMENT_BYTES]
        frames.append(header(kind, session_id, seq, index, total, major, minor) + chunk)
    return frames


def discovery_body(seconds_left, hw_rev=HW_REV, capabilities=0):
    return struct.pack("<BBBBI", SUITE, DEVICE_ROLE_GAUGE, seconds_left, len(hw_rev), capabilities) + hw_rev


def transcript_hash(session_id, salt, a_bytes, b_padded, m1, m2):
    return p.sha256(p.label(TH_LABEL) + session_id + bytes([SUITE]) + salt + a_bytes + b_padded + m1 + m2)


def key_schedule(session_id, salt, a_bytes, b_padded, m1, m2, session_key):
    th = transcript_hash(session_id, salt, a_bytes, b_padded, m1, m2)
    prk = p.hkdf_extract(th, session_key)
    return {
        "TH": th,
        "prk": prk,
        "k_c2d": p.hkdf_expand(prk, p.label(C2D_LABEL), 32),
        "k_d2c": p.hkdf_expand(prk, p.label(D2C_LABEL), 32),
    }


def record_nonce(direction, seq):
    return bytes([direction, 0, 0]) + struct.pack("<I", seq) + b"\x00" * 5


def seal(keys, direction, session_id, seq, inner):
    key = keys["k_c2d"] if direction == DIR_CONSOLE_TO_DEVICE else keys["k_d2c"]
    aad = header(KINDS["SEALED"], session_id, seq, 0, 1)[:14]
    return p.aead_seal(key, record_nonce(direction, seq), aad, inner)


def usb_header(message_type, flags, request_id, payload_length):
    return struct.pack("<BBBBHHII", 0x4F, 0x44, 1, 0, message_type, flags, request_id, payload_length)


def frames_hex(frames):
    return [frame.hex() for frame in frames]


# ---------------------------------------------------------------------------------------------
# The reference responder: device C's side of § V1 provisioning bootstrap, as a model
# ---------------------------------------------------------------------------------------------

class Reassembler:
    """One message at a time, as § Session rules > Reassembly says."""

    def __init__(self):
        self.key = None
        self.parts = {}

    @staticmethod
    def malformed(frame):
        if len(frame) < HEADER_BYTES or len(frame) > FRAME_MAX_BYTES:
            return True
        frag_index, frag_total = frame[14], frame[15]
        body = frame[HEADER_BYTES:]
        if frag_total == 0 or frag_total > MAX_FRAGMENTS or frag_index >= frag_total:
            return True
        if not body:
            return True
        if frag_index < frag_total - 1 and len(body) != FRAGMENT_BYTES:
            return True
        return False

    def add(self, frame):
        """Returns the completed message bytes, or None."""
        kind, seq = frame[3], struct.unpack_from("<H", frame, 12)[0]
        frag_index, frag_total = frame[14], frame[15]
        key = (seq, kind, frag_total)
        if key != self.key:
            self.key = key
            self.parts = {}
        self.parts[frag_index] = frame[HEADER_BYTES:]
        if len(self.parts) == frag_total:
            message = b"".join(self.parts[index] for index in range(frag_total))
            self.key = None
            self.parts = {}
            return message
        return None


class Responder:
    """Device C in one provisioning window. Times are milliseconds since the gesture."""

    def __init__(self, session_id, salt, b_draws, code=CODE):
        self.session_id = session_id
        self.salt = salt
        self.verifier = p.srp_verifier(IDENTITY, code, salt)
        self.b_draws = list(b_draws)
        self.reassembler = Reassembler()
        self.last_seq = 0
        self.last_answer = []
        self.failures = 0
        self.attempt = None
        self.keys = None
        self.confirmed_at = None
        self.peer_mac = None
        self.closed = False
        self.start_times = []

    def window_open(self, now):
        if self.closed:
            return False
        if self.confirmed_at is None:
            return now < WINDOW_MS
        return now < self.confirmed_at + TRANSACTION_MS

    def receive(self, frame, mac, now):
        """Returns the list of frames C sends back to `mac`; empty means dropped."""
        if not self.window_open(now):
            self.closed = True
            return []
        if len(frame) < HEADER_BYTES or frame[0] != MAGIC or frame[1] != MAJOR:
            return []
        if frame[4:12] != self.session_id:
            return []
        if Reassembler.malformed(frame):
            return []
        if self.confirmed_at is not None and mac != self.peer_mac:
            return []
        message = self.reassembler.add(frame)
        if message is None:
            return []
        kind = frame[3]
        seq = struct.unpack_from("<H", frame, 12)[0]
        aad = frame[:14]
        if seq == 0:
            return []
        if seq == self.last_seq:
            return list(self.last_answer)
        if seq != self.last_seq + 1:
            return []
        answer = self.process(kind, seq, message, aad, mac, now)
        if answer is None:
            return []
        self.last_seq = seq
        self.last_answer = answer
        return list(answer)

    def reject(self, seq, reason):
        body = bytes([REJECT_REASONS[reason], MAX_ATTEMPTS - self.failures])
        return fragment(KINDS["PAKE_REJECT"], self.session_id, seq, body)

    def process(self, kind, seq, message, aad, mac, now):
        if kind == KINDS["PAKE_START"]:
            return self.pake_start(seq, message, now)
        if kind == KINDS["PAKE_PROOF"]:
            return self.pake_proof(seq, message, mac, now)
        if kind == KINDS["SEALED"]:
            return self.sealed(seq, message, aad)
        return None

    def pake_start(self, seq, message, now):
        if self.keys is not None:
            return self.reject(seq, "BAD_STATE")
        recent = [moment for moment in self.start_times if now - moment < 1000]
        if len(recent) >= PAKE_START_PER_SECOND:
            return None
        self.start_times = recent + [now]
        self.attempt = None
        if message[0] != SUITE:
            return self.reject(seq, "UNSUPPORTED_SUITE")
        a_bytes = message[1:]
        if len(a_bytes) < 384:
            return self.reject(seq, "BAD_PUBLIC_VALUE")
        a_bytes = a_bytes[:384]
        a_value = p.b2i(a_bytes)
        if a_value < 1 or a_value >= p.SRP_N:
            return self.reject(seq, "BAD_PUBLIC_VALUE")
        b = p.b2i(self.b_draws.pop(0))
        b_value = p.srp_server_public(self.verifier, b)
        b_min = p.i2b(b_value)
        u = p.srp_u(a_bytes, b_min)
        secret = p.srp_server_secret(a_value, self.verifier, u, b)
        key = p.srp_session_key(secret)
        self.attempt = {"a_bytes": a_bytes, "b_padded": p.i2b(b_value, 384), "b_min": b_min, "K": key}
        return fragment(KINDS["PAKE_CHALLENGE"], self.session_id, seq, self.salt + p.i2b(b_value, 384))

    def pake_proof(self, seq, message, mac, now):
        if self.keys is not None or self.attempt is None:
            return self.reject(seq, "BAD_STATE")
        attempt = self.attempt
        self.attempt = None
        m1 = p.srp_m1(IDENTITY, self.salt, attempt["a_bytes"], attempt["b_min"], attempt["K"])
        if message[:64] != m1:
            self.failures += 1
            if self.failures >= MAX_ATTEMPTS:
                answer = self.reject(seq, "LOCKED_OUT")
                self.closed = True
                return answer
            return self.reject(seq, "WRONG_PROOF")
        m2 = p.srp_m2(attempt["a_bytes"], m1, attempt["K"])
        self.keys = key_schedule(self.session_id, self.salt, attempt["a_bytes"], attempt["b_padded"], m1, m2, attempt["K"])
        self.confirmed_at = now
        self.peer_mac = mac
        return fragment(KINDS["PAKE_CONFIRM"], self.session_id, seq, m2)

    def sealed(self, seq, message, aad):
        if self.keys is None:
            return self.reject(seq, "BAD_STATE")
        inner = p.aead_open(self.keys["k_c2d"], record_nonce(DIR_CONSOLE_TO_DEVICE, seq), aad, message)
        if inner is None:
            return None
        if not inner:
            reply = bytes([INNER_TYPES["ERROR"]]) + struct.pack("<H", INNER_ERRORS["MALFORMED_INNER"])
        elif inner[0] in (INNER_TYPES["PRODUCT_RECORD"], INNER_TYPES["E2E_ENVELOPE"]):
            raise ValueError("scenarios here carry no product record or envelope; their answers are docs/17's and class 11's")
        else:
            reply = bytes([INNER_TYPES["ERROR"]]) + struct.pack("<H", INNER_ERRORS["UNSUPPORTED_INNER_TYPE"])
        return fragment(KINDS["SEALED"], self.session_id, seq, seal(self.keys, DIR_DEVICE_TO_CONSOLE, self.session_id, seq, reply))


# ---------------------------------------------------------------------------------------------
# The Console side used to build the scenarios' requests
# ---------------------------------------------------------------------------------------------

class Requester:
    def __init__(self, session_id, a_draws, code=CODE):
        self.session_id = session_id
        self.a_draws = list(a_draws)
        self.code = code
        self.a_bytes = None
        self.challenge = None
        self.keys = None

    def start(self, seq, suite=SUITE, a_override=None, minor=MINOR, trailing=b""):
        if a_override is None:
            self.a = p.b2i(self.a_draws.pop(0))
            self.a_bytes = p.i2b(p.srp_client_public(self.a), 384)
            a_field = self.a_bytes
        else:
            a_field = a_override
        return fragment(KINDS["PAKE_START"], self.session_id, seq, bytes([suite]) + a_field + trailing, minor=minor)

    def proof(self, seq, challenge_message, code=None):
        salt, b_padded = challenge_message[:16], challenge_message[16:400]
        b_value = p.b2i(b_padded)
        x = p.srp_x(IDENTITY, code or self.code, salt)
        u = p.srp_u(self.a_bytes, p.i2b(b_value))
        key = p.srp_session_key(p.srp_client_secret(b_value, x, self.a, u))
        m1 = p.srp_m1(IDENTITY, salt, self.a_bytes, p.i2b(b_value), key)
        self.pending = (salt, b_padded, m1, key)
        return fragment(KINDS["PAKE_PROOF"], self.session_id, seq, m1)

    def confirm(self, m2):
        salt, b_padded, m1, key = self.pending
        if m2 != p.srp_m2(self.a_bytes, m1, key):
            raise ValueError("M2 mismatch")
        self.keys = key_schedule(self.session_id, salt, self.a_bytes, b_padded, m1, m2, key)

    def sealed(self, seq, inner):
        return fragment(KINDS["SEALED"], self.session_id, seq, seal(self.keys, DIR_CONSOLE_TO_DEVICE, self.session_id, seq, inner))


def message_of(frames):
    reassembler = Reassembler()
    message = None
    for frame in frames:
        message = reassembler.add(frame)
    return message


# ---------------------------------------------------------------------------------------------
# Scenarios
# ---------------------------------------------------------------------------------------------

class ScenarioBuilder:
    def __init__(self, name, description, b_draws, a_draws, session_id=SESSION_ID, salt=SALT_MAIN):
        self.name = name
        self.description = description
        self.device = Responder(session_id, salt, b_draws)
        self.console = Requester(session_id, a_draws)
        self.steps = []
        self.b_draws = [b.hex() for b in b_draws]
        self.a_draws = [a.hex() for a in a_draws]
        self.salt = salt
        self.session_id = session_id

    def send(self, label, frames, at_ms, mac=CONSOLE_MAC, note=""):
        out = []
        for frame in frames:
            out.extend(self.device.receive(frame, mac, at_ms))
        step = {
            "step": label,
            "at_ms": at_ms,
            "from_mac": mac,
            "in": frames_hex(frames),
            "out": frames_hex(out),
        }
        if note:
            step["note"] = note
        self.steps.append(step)
        return out

    def document(self):
        return {
            "name": self.name,
            "description": self.description,
            "device": {
                "session_id_hex": self.session_id.hex(),
                "code_ascii": CODE.decode("ascii"),
                "salt_hex": self.salt.hex(),
                "b_draws_hex": self.b_draws,
            },
            "console": {"a_draws_hex": self.a_draws},
            "steps": self.steps,
        }


def b_draw(index):
    return B_MAIN if index == 0 else derived_secret("b", index)


def a_draw(index):
    return A_SECRET if index == 0 else derived_secret("a", index)


def unsupported_inner(console, seq):
    return console.sealed(seq, bytes([0x7F]) + b"opaque")


def handshake(builder, at_ms=0):
    challenge = builder.send("pake_start", builder.console.start(1), at_ms)
    confirm = builder.send("pake_proof", builder.console.proof(2, message_of(challenge)), at_ms + 50)
    builder.console.confirm(message_of(confirm))
    return challenge, confirm


def build_scenarios():
    scenarios = []

    builder = ScenarioBuilder(
        "handshake_then_sealed_records",
        "PAKE_START, PAKE_PROOF and two sealed records. An unknown inner type draws ERROR 1, sealed under k_d2c. Responses are unicast to the requesting MAC with the request's seq.",
        [b_draw(0)], [a_draw(0)])
    handshake(builder)
    builder.send("sealed_unknown_inner_type", unsupported_inner(builder.console, 3), 200)
    builder.send("sealed_empty_inner", builder.console.sealed(4, b""), 250,
                 note="A sealed record with no inner_type byte draws ERROR 2.")
    scenarios.append(builder.document())

    builder = ScenarioBuilder(
        "retransmissions_are_answered_from_the_cache",
        "A complete request whose seq equals the last answered seq is answered with the exact frames of that answer, and nothing runs again: no new b is drawn, and the sealed answer is not re-encrypted.",
        [b_draw(0)], [a_draw(0)])
    start = builder.console.start(1)
    builder.send("pake_start", start, 0)
    builder.send("pake_start_repeated", start, 300, note="Same frames, same answer. The device's b draw list has one entry, so a second draw would fail.")
    challenge = message_of([bytes.fromhex(h) for h in builder.steps[0]["out"]])
    proof = builder.console.proof(2, challenge)
    confirm = builder.send("pake_proof", proof, 400)
    builder.console.confirm(message_of(confirm))
    builder.send("pake_proof_repeated", proof, 700)
    sealed = unsupported_inner(builder.console, 3)
    builder.send("sealed", sealed, 800)
    builder.send("sealed_repeated", sealed, 1100)
    scenarios.append(builder.document())

    builder = ScenarioBuilder(
        "seq_outside_the_lockstep_is_dropped",
        "Only seq L and L + 1 are acted on. seq 0 is DISCOVERY's and no request uses it.",
        [b_draw(0)], [a_draw(0)])
    builder.send("seq_0_dropped", builder.console.start(0, a_override=p.i2b(p.srp_client_public(p.b2i(a_draw(0))), 384)), 0)
    builder.send("seq_2_while_expecting_1_dropped", builder.console.start(2, a_override=p.i2b(p.srp_client_public(p.b2i(a_draw(0))), 384)), 10)
    challenge = builder.send("pake_start", builder.console.start(1), 20)
    builder.send("seq_3_while_expecting_2_dropped", builder.console.proof(3, message_of(challenge)), 30)
    confirm = builder.send("pake_proof", builder.console.proof(2, message_of(challenge)), 40)
    builder.console.confirm(message_of(confirm))
    scenarios.append(builder.document())

    builder = ScenarioBuilder(
        "a_sealed_record_that_fails_authentication_is_dropped",
        "A SEALED request whose tag does not verify is dropped and does not advance L, so an injected frame cannot desynchronise the session. The genuine record with the same seq is then processed.",
        [b_draw(0)], [a_draw(0)])
    handshake(builder)
    genuine = unsupported_inner(builder.console, 3)
    tampered = bytearray(genuine[0])
    tampered[-1] ^= 0x01
    builder.send("sealed_seq_3_tag_bit_flipped", [bytes(tampered)], 200)
    tampered_header = bytearray(genuine[0])
    tampered_header[2] = 1
    builder.send("sealed_seq_3_minor_changed_in_aad", [bytes(tampered_header)], 210,
                 note="The AAD is frame bytes 0 to 13, minor included, so changing it fails the tag.")
    builder.send("sealed_seq_3_genuine", genuine, 220)
    scenarios.append(builder.document())

    builder = ScenarioBuilder(
        "three_wrong_proofs_close_the_window",
        "Each failed PAKE_PROOF is one attempt. A new PAKE_START after a reject draws a new b, so B differs. The third failure answers LOCKED_OUT with 0 attempts left, and C then drops every frame of the session.",
        [b_draw(0), b_draw(1), b_draw(2)], [a_draw(0), a_draw(1), a_draw(2), a_draw(3)])
    seq = 1
    for attempt in range(3):
        challenge = builder.send("pake_start_attempt_{0}".format(attempt + 1), builder.console.start(seq), attempt * 2000)
        builder.send("pake_proof_wrong_code_attempt_{0}".format(attempt + 1),
                     builder.console.proof(seq + 1, message_of(challenge), code=WRONG_CODE), attempt * 2000 + 50)
        seq += 2
    builder.send("pake_start_after_lockout_dropped", builder.console.start(seq), 7000)
    scenarios.append(builder.document())

    builder = ScenarioBuilder(
        "messages_out_of_state_draw_bad_state",
        "A proof with no attempt open, and a sealed record before the PAKE completes, draw BAD_STATE and use no attempt. After PAKE_CONFIRM, a PAKE_START or PAKE_PROOF draws BAD_STATE too.",
        [b_draw(0)], [a_draw(0)])
    builder.send("pake_proof_without_start", [bytes(header(KINDS["PAKE_PROOF"], SESSION_ID, 1, 0, 1)) + bytes(64)], 0)
    builder.send("sealed_before_confirm", [bytes(header(KINDS["SEALED"], SESSION_ID, 2, 0, 1)) + bytes(17 + 16)], 10)
    challenge = builder.send("pake_start", builder.console.start(3), 20)
    confirm = builder.send("pake_proof", builder.console.proof(4, message_of(challenge)), 30)
    builder.console.confirm(message_of(confirm))
    builder.send("pake_start_after_confirm", builder.console.start(5, a_override=p.i2b(p.srp_client_public(p.b2i(a_draw(0))), 384)), 40)
    builder.send("pake_proof_after_confirm", [bytes(header(KINDS["PAKE_PROOF"], SESSION_ID, 6, 0, 1)) + bytes(64)], 50)
    scenarios.append(builder.document())

    builder = ScenarioBuilder(
        "pake_start_is_rate_limited",
        "C acts on at most two PAKE_STARTs in any 1000 ms and drops the rest without advancing L. The dropped request is retransmitted later and processed.",
        [b_draw(0), b_draw(1), b_draw(2)], [a_draw(0), a_draw(1), a_draw(2)])
    builder.send("pake_start_1", builder.console.start(1), 0)
    builder.send("pake_start_2", builder.console.start(2), 100)
    third = builder.console.start(3)
    builder.send("pake_start_3_dropped", third, 200)
    builder.send("pake_start_3_retransmitted", third, 1001)
    scenarios.append(builder.document())

    builder = ScenarioBuilder(
        "the_window_closes_at_120_s",
        "C's window runs 120 s from the gesture to PAKE_CONFIRM on its monotonic clock. A PAKE_START at 120.000 s is dropped, and C forgets the session.",
        [b_draw(0)], [a_draw(0)])
    start = builder.console.start(1)
    builder.send("pake_start_at_119_999_ms", start, 119999)
    builder.send("pake_start_repeated_at_120_000_ms_dropped", start, 120000)
    scenarios.append(builder.document())

    builder = ScenarioBuilder(
        "the_transaction_closes_300_s_after_confirm",
        "After PAKE_CONFIRM, C allows 300 s to CommitProvision. A sealed record at confirm + 300 s is dropped, and C has erased its keys.",
        [b_draw(0)], [a_draw(0)])
    handshake(builder, at_ms=1000)
    builder.send("sealed_at_confirm_plus_299_999_ms", unsupported_inner(builder.console, 3), 1050 + 299999)
    builder.send("sealed_at_confirm_plus_300_000_ms_dropped", unsupported_inner(builder.console, 4), 1050 + 300000)
    scenarios.append(builder.document())

    builder = ScenarioBuilder(
        "versions_and_unknown_values",
        "A first byte other than 0xA8 and a major other than 1 are dropped. A higher minor is accepted, and bytes after a body's known fields are ignored. An unknown kind is ignored and does not advance L. An unknown suite draws UNSUPPORTED_SUITE.",
        [b_draw(0)], [a_draw(0)])
    a_fixed = p.i2b(p.srp_client_public(p.b2i(a_draw(0))), 384)
    not_bootstrap = bytearray(builder.console.start(1, a_override=a_fixed)[0])
    not_bootstrap[0] = 0xA7
    builder.send("first_byte_0xa7_dropped", [bytes(not_bootstrap)], 0, note="Only the first fragment is sent: it is dropped before reassembly.")
    builder.send("major_2_dropped", fragment(KINDS["PAKE_START"], SESSION_ID, 1, bytes([SUITE]) + a_fixed, major=2), 10)
    builder.send("unknown_kind_0x30_ignored", fragment(0x30, SESSION_ID, 1, b"\x00\x01"), 20)
    builder.send("unknown_suite_rejected", builder.console.start(1, suite=0x02, a_override=a_fixed), 30)
    builder.send("minor_1_with_two_trailing_bytes_accepted", builder.console.start(2, minor=1, trailing=b"\xee\xee"), 40)
    scenarios.append(builder.document())

    builder = ScenarioBuilder(
        "public_values_outside_the_group_are_refused",
        "C refuses an A that is not 384 bytes or not in [1, N - 1] before esp_srp.c sees it. No attempt is used and no b is drawn. A frame of another session_id is dropped.",
        [b_draw(0)], [a_draw(0)])
    builder.send("a_zero", builder.console.start(1, a_override=bytes(384)), 0)
    builder.send("a_equal_to_n", builder.console.start(2, a_override=p.i2b(p.SRP_N, 384)), 600)
    builder.send("a_above_n", builder.console.start(3, a_override=p.i2b(p.SRP_N + 1, 384)), 1200)
    builder.send("a_383_bytes", builder.console.start(4, a_override=p.i2b(p.srp_client_public(p.b2i(a_draw(0))), 384)[1:]), 1800)
    builder.send("other_session_id_dropped", fragment(KINDS["PAKE_START"], OTHER_SESSION_ID, 5, bytes([SUITE]) + p.i2b(p.srp_client_public(p.b2i(a_draw(0))), 384)), 2400)
    builder.send("valid_start", builder.console.start(5), 3000)
    scenarios.append(builder.document())

    builder = ScenarioBuilder(
        "after_confirm_only_the_confirming_mac_is_heard",
        "Before PAKE_CONFIRM any MAC may send the next request. After it, C accepts frames of the session only from the MAC that completed the PAKE.",
        [b_draw(0)], [a_draw(0)])
    handshake(builder)
    builder.send("sealed_from_another_mac_dropped", unsupported_inner(builder.console, 3), 200, mac=OTHER_MAC)
    builder.send("sealed_from_the_confirming_mac", unsupported_inner(builder.console, 3), 210)
    scenarios.append(builder.document())

    return scenarios


# ---------------------------------------------------------------------------------------------
# Byte-exact frames, sealed product records, fragmentation and reassembly
# ---------------------------------------------------------------------------------------------

def build_frames(srp):
    main = srp["cases"][0]
    a_bytes = bytes.fromhex(main["A_hex"])
    b_padded = bytes.fromhex(main["B_hex"])
    m1 = bytes.fromhex(main["M1_hex"])
    m2 = bytes.fromhex(main["M2_hex"])
    frames = []

    def add(name, direction, kind, seq, message, note=""):
        entry = {
            "name": name,
            "direction": direction,
            "kind": kind,
            "seq": seq,
            "message_hex": message.hex(),
            "message_length": len(message),
            "frames_hex": frames_hex(fragment(KINDS[kind], SESSION_ID, seq, message)),
        }
        if note:
            entry["note"] = note
        frames.append(entry)

    add("discovery_at_window_open", "device_to_broadcast", "DISCOVERY", 0, discovery_body(120),
        "suite 1, role 3 (Gauge), 120 s left, hw_rev_len 21, capabilities 0, then the hardware revision. The visual identifier shown on C and in the Console is 5B77.")
    add("discovery_no_hw_rev", "device_to_broadcast", "DISCOVERY", 0, discovery_body(7, hw_rev=b""))
    add("pake_start", "console_to_device", "PAKE_START", 1, bytes([SUITE]) + a_bytes)
    add("pake_challenge", "device_to_console", "PAKE_CHALLENGE", 1, SALT_MAIN + b_padded)
    add("pake_proof", "console_to_device", "PAKE_PROOF", 2, m1)
    add("pake_confirm", "device_to_console", "PAKE_CONFIRM", 2, m2)
    for reason, value in REJECT_REASONS.items():
        left = {"WRONG_PROOF": 2, "LOCKED_OUT": 0}.get(reason, 3)
        add("pake_reject_" + reason.lower(), "device_to_console", "PAKE_REJECT", 2, bytes([value, left]))

    b383 = srp["cases"][2]
    add("pake_challenge_b_min_383_bytes", "device_to_console", "PAKE_CHALLENGE", 1,
        SALT_MAIN + bytes.fromhex(b383["B_hex"]),
        "B is sent left-padded to 384 bytes even when its minimal form is 383.")
    return frames


def build_key_schedules(srp):
    out = []
    for case in srp["cases"]:
        keys = key_schedule(SESSION_ID, bytes.fromhex(case["salt_hex"]), bytes.fromhex(case["A_hex"]),
                            bytes.fromhex(case["B_hex"]), bytes.fromhex(case["M1_hex"]),
                            bytes.fromhex(case["M2_hex"]), bytes.fromhex(case["K_hex"]))
        out.append({
            "srp_case": case["name"],
            "session_id_hex": SESSION_ID.hex(),
            "suite": SUITE,
            "TH_hex": keys["TH"].hex(),
            "prk_hex": keys["prk"].hex(),
            "k_c2d_hex": keys["k_c2d"].hex(),
            "k_d2c_hex": keys["k_d2c"].hex(),
        })
    return out


def build_sealed(srp):
    main = srp["cases"][0]
    keys = key_schedule(SESSION_ID, SALT_MAIN, bytes.fromhex(main["A_hex"]), bytes.fromhex(main["B_hex"]),
                        bytes.fromhex(main["M1_hex"]), bytes.fromhex(main["M2_hex"]), bytes.fromhex(main["K_hex"]))
    transaction_id = bytes(range(0xD0, 0xE0))
    chunk = bytes((index * 7 + 3) & 0xFF for index in range(1024))
    chunk_payload = p.pb_bytes(1, transaction_id) + p.pb_uint(2, 0) + p.pb_bytes(3, chunk)
    chunk_text = "transaction_id: {0}\noffset: 0\ndata: <1024 bytes, byte i = (7 i + 3) mod 256>".format(p.text_bytes(transaction_id))
    response_payload = p.pb_message(1, b"") + p.pb_uint(2, 1024)
    cases = [
        ("product_record_hello_request", DIR_CONSOLE_TO_DEVICE, 3,
         bytes([INNER_TYPES["PRODUCT_RECORD"]]) + usb_header(0x0001, 0x0001, 1, 0),
         "A payload-free Hello request with request ID 1, docs/17's framing vector 1 without its CRC.", None),
        ("error_unsupported_inner_type", DIR_DEVICE_TO_CONSOLE, 4,
         bytes([INNER_TYPES["ERROR"]]) + struct.pack("<H", INNER_ERRORS["UNSUPPORTED_INNER_TYPE"]),
         "C's answer to a sealed request of an unknown inner type at seq 4.", None),
        ("product_record_write_provision_chunk_1024", DIR_CONSOLE_TO_DEVICE, 5,
         bytes([INNER_TYPES["PRODUCT_RECORD"]]) + usb_header(0x0011, 0x0001, 2, len(chunk_payload)) + chunk_payload,
         "WriteProvisionChunk (0x0011) with 1024 data bytes, request ID 2: five fragments.",
         {"message": "obduck.usb.WriteProvisionChunkRequest", "payload_hex": chunk_payload.hex(), "protoc_text": chunk_text}),
        ("product_record_write_provision_chunk_response", DIR_DEVICE_TO_CONSOLE, 5,
         bytes([INNER_TYPES["PRODUCT_RECORD"]]) + usb_header(0x0011, 0x0002, 2, len(response_payload)) + response_payload,
         "Its response: status OK, next_offset 1024.",
         {"message": "obduck.usb.WriteProvisionChunkResponse", "payload_hex": response_payload.hex(),
          "protoc_text": "status {}\nnext_offset: 1024"}),
    ]
    out = []
    for name, direction, seq, inner, note, payload in cases:
        sealed = seal(keys, direction, SESSION_ID, seq, inner)
        entry = {
            "name": name,
            "note": note,
            "direction": "console_to_device" if direction == DIR_CONSOLE_TO_DEVICE else "device_to_console",
            "key": "k_c2d" if direction == DIR_CONSOLE_TO_DEVICE else "k_d2c",
            "seq": seq,
            "nonce_hex": record_nonce(direction, seq).hex(),
            "aad_hex": header(KINDS["SEALED"], SESSION_ID, seq, 0, 1)[:14].hex(),
            "inner_hex": inner.hex(),
            "sealed_hex": sealed.hex(),
            "frames_hex": frames_hex(fragment(KINDS["SEALED"], SESSION_ID, seq, sealed)),
        }
        if payload:
            entry["usb_payload"] = payload
        out.append(entry)
    return {"keys_from_srp_case": "main", "cases": out}


def build_fragmentation():
    def message(length):
        return bytes((index * 13 + 1) & 0xFF for index in range(length))

    sender = []
    for length in (1, 234, 235, 2340):
        frames = fragment(KINDS["SEALED"], SESSION_ID, 7, message(length))
        sender.append({
            "message_length": length,
            "frag_total": len(frames),
            "fragment_lengths": [len(frame) - HEADER_BYTES for frame in frames],
            "frames_hex": frames_hex(frames) if length <= 235 else None,
        })
    sender.append({"message_length": 2341, "frag_total": None, "fragment_lengths": None, "frames_hex": None,
                   "note": "Refused at the sender: no message exceeds 10 fragments."})

    def frame_with(kind=KINDS["SEALED"], seq=7, index=0, total=1, body=b"\x55"):
        return header(kind, SESSION_ID, seq, index, total) + body

    two = fragment(KINDS["SEALED"], SESSION_ID, 7, message(300))
    two_other_seq = fragment(KINDS["SEALED"], SESSION_ID, 8, message(400))
    three = fragment(KINDS["SEALED"], SESSION_ID, 7, message(600))
    reassembly = [
        {"name": "in_order", "frames_hex": frames_hex(two), "message_hex": message(300).hex()},
        {"name": "second_fragment_first", "frames_hex": frames_hex([two[1], two[0]]), "message_hex": message(300).hex()},
        {"name": "duplicate_fragment_overwrites", "frames_hex": frames_hex([two[0], two[0], two[1]]), "message_hex": message(300).hex()},
        {"name": "another_seq_mid_message_replaces_it",
         "frames_hex": frames_hex([two[0], two_other_seq[0], two_other_seq[1]]), "message_hex": message(400).hex(),
         "note": "seq 8's first fragment replaces seq 7's partial message."},
        {"name": "a_changed_frag_total_replaces_it",
         "frames_hex": frames_hex([two[0], three[0], three[1], three[2]]), "message_hex": message(600).hex()},
        {"name": "the_old_message_cannot_complete_after_replacement",
         "frames_hex": frames_hex([two[0], two_other_seq[0], two[1]]), "message_hex": None},
    ]
    malformed = [
        {"name": "frag_total_0", "frame_hex": frame_with(total=0).hex()},
        {"name": "frag_total_11", "frame_hex": frame_with(total=11).hex()},
        {"name": "frag_index_equal_to_frag_total", "frame_hex": frame_with(index=2, total=2).hex()},
        {"name": "non_last_fragment_of_233_bytes", "frame_hex": frame_with(index=0, total=2, body=b"\x55" * 233).hex()},
        {"name": "non_last_fragment_of_235_bytes", "frame_hex": frame_with(index=0, total=2, body=b"\x55" * 235).hex()},
        {"name": "empty_fragment", "frame_hex": frame_with(body=b"").hex()},
        {"name": "frame_of_15_bytes", "frame_hex": frame_with(body=b"")[:15].hex()},
        {"name": "frame_of_251_bytes", "frame_hex": frame_with(index=1, total=2, body=b"\x55" * 235).hex()},
    ]
    for case in malformed:
        if not Reassembler.malformed(bytes.fromhex(case["frame_hex"])):
            p.die("malformed case {0} is accepted by the model".format(case["name"]))
    for case in reassembly:
        if message_of([bytes.fromhex(h) for h in case["frames_hex"]]) != (bytes.fromhex(case["message_hex"]) if case["message_hex"] else None):
            p.die("reassembly case {0} disagrees with the model".format(case["name"]))
    return {"sender": sender, "reassembly": reassembly, "malformed": malformed}


def build_requester(srp):
    """What the Console must refuse in C's answers."""
    main = srp["cases"][0]
    m2 = bytearray(bytes.fromhex(main["M2_hex"]))
    m2[0] ^= 0x80
    return [
        {"name": "b_zero", "challenge_message_hex": (SALT_MAIN + bytes(384)).hex(), "expect": "abort: B is not in [1, N - 1]"},
        {"name": "b_equal_to_n", "challenge_message_hex": (SALT_MAIN + p.i2b(p.SRP_N, 384)).hex(), "expect": "abort: B is not in [1, N - 1]"},
        {"name": "b_above_n", "challenge_message_hex": (SALT_MAIN + p.i2b(p.SRP_N + 5, 384)).hex(), "expect": "abort: B is not in [1, N - 1]"},
        {"name": "m2_wrong", "srp_case": "main", "confirm_message_hex": bytes(m2).hex(),
         "expect": "abort: M2 does not verify (compared in constant time); no key is derived"},
        {"name": "discovery_major_2", "frame_hex": (header(KINDS["DISCOVERY"], SESSION_ID, 0, 0, 1, major=2) + discovery_body(100)).hex(),
         "expect": "refuse to start: incompatible device firmware"},
        {"name": "discovery_minor_1_with_trailing_bytes", "frame_hex": (header(KINDS["DISCOVERY"], SESSION_ID, 0, 0, 1, minor=1) + discovery_body(100) + b"\x01\x02").hex(),
         "expect": "accept: a higher minor is accepted and bytes after the known fields are ignored"},
        {"name": "response_for_another_seq", "outstanding_seq": 2,
         "frame_hex": fragment(KINDS["PAKE_CONFIRM"], SESSION_ID, 1, bytes.fromhex(main["M2_hex"]))[0].hex(),
         "expect": "ignore: the Console accepts response frames only for its outstanding seq"},
    ]


def build():
    srp = build_srp()
    document = {
        "spec": "OBDuck wire-format class 12: V1 provisioning bootstrap v1",
        "wire_format_class": 12,
        "source": "docs/14-wire-format.md § V1 provisioning bootstrap — frozen; docs/16-v1-wireless-provisioning.md; D-096",
        "generated_by": "tools/vectors/gen_bootstrap_v1.py (run with --check to compare; tools/tests/test_v1_vectors.py recomputes every byte with cryptography and hashlib)",
        "key_material_warning": "Every code, salt, exponent and key here is a public test pattern. None may appear in a product image (D-060).",
        "how_to_run": {
            "srp": "Gauge firmware: for each case, seed esp_srp.c's random source with b_hex, call esp_srp_set_salt_verifier(salt, verifier_min), esp_srp_srv_pubkey_from_salt_verifier() and compare B_min, esp_srp_get_session_key(A) and compare K, esp_srp_exchange_proofs(I, M1) and compare M2; the wrong-code M1 must fail. Console: from code, salt, a and B, compute A, x, u, S, K, M1 and M2 and compare.",
            "key_schedule": "Both ends: TH, prk, k_c2d and k_d2c from the SRP case named.",
            "frames": "Both ends: fragmenting message_hex gives frames_hex, and reassembling frames_hex gives message_hex.",
            "sealed": "Both ends: sealing inner_hex under the named key, nonce and AAD gives sealed_hex, and opening it gives inner_hex. usb_payload, where present, is reproduced by protoc --encode with schema/usb.proto.",
            "scenarios": "Gauge firmware runs device C: a fresh window at at_ms 0 with the device block's session_id, code and salt, its random source returning b_draws_hex in order. Feed each step's in frames, from from_mac, at at_ms; C must send exactly the out frames, in order, to that MAC, and nothing when out is empty. DISCOVERY frames are not listed in out. Console TypeScript, with a_draws_hex as its random source, must build each step's in frames that come from a genuine request and accept the out frames.",
            "requester": "Console TypeScript: each case is refused or accepted as expect says.",
        },
        "constants": {
            "magic": MAGIC,
            "major": MAJOR,
            "minor": MINOR,
            "header_bytes": HEADER_BYTES,
            "fragment_bytes": FRAGMENT_BYTES,
            "max_fragments": MAX_FRAGMENTS,
            "max_message_bytes": MAX_MESSAGE_BYTES,
            "max_frame_bytes": FRAME_MAX_BYTES,
            "suite": SUITE,
            "kinds": KINDS,
            "reject_reasons": REJECT_REASONS,
            "inner_types": INNER_TYPES,
            "inner_errors": INNER_ERRORS,
            "directions": {"console_to_device": DIR_CONSOLE_TO_DEVICE, "device_to_console": DIR_DEVICE_TO_CONSOLE},
            "window_ms": WINDOW_MS,
            "transaction_ms": TRANSACTION_MS,
            "max_failed_proofs": MAX_ATTEMPTS,
            "pake_start_per_1000_ms": PAKE_START_PER_SECOND,
            "labels_ascii": {"transcript": TH_LABEL, "console_to_device": C2D_LABEL, "device_to_console": D2C_LABEL},
            "visual_identifier": {"session_id_hex": SESSION_ID.hex(), "shown": SESSION_ID[:2].hex().upper()},
        },
        "srp": srp,
        "key_schedule": build_key_schedules(srp),
        "frames": build_frames(srp),
        "sealed": build_sealed(srp),
        "fragmentation": build_fragmentation(),
        "scenarios": build_scenarios(),
        "requester": build_requester(srp),
    }
    return {FILE_NAME: document}


def main(argv=None):
    return p.main_for(build, [FILE_NAME], argv)


if __name__ == "__main__":
    sys.exit(main())
