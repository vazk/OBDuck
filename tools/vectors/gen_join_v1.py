#!/usr/bin/env python3
"""Generate wire-format vector class 16, the V1 join proof (D-097).

    python3 tools/vectors/gen_join_v1.py           write schema/testvectors/join_proof_v1.json
    python3 tools/vectors/gen_join_v1.py --check   compare with the committed file

Built from `14-wire-format.md` § *V1 join proof — frozen*: the join-proof keys from the frozen
pair-root KDF (D-044), every JOIN body byte for byte, the verifier's answers in each scenario
(A's promotion, B's peer confirmation), and the prover's verdict on each answer. None of these
messages carries a random value, so every answer is byte-exact. `tools/tests/test_v1_vectors.py`
recomputes the keys with `cryptography` and the tags with `hmac`.

Every key and identifier here is a public test pattern (D-060).
"""

import hmac
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from vectors import primitives as p  # noqa: E402

FILE_NAME = "join_proof_v1.json"

KINDS = {"JOIN_PROOF": 0x01, "JOIN_ACCEPTED": 0x02, "PEER_CONFIRMED": 0x03}
VERSION = 1
TAG_BYTES = 32
LENGTHS = {"JOIN_PROOF": 120, "JOIN_ACCEPTED": 188, "PEER_CONFIRMED": 120}
TAG_LABEL = "OBDuck/join/v1"
STATUS = {"OK": 0, "INVALID_ARGUMENT": 1, "UNSUPPORTED": 2, "WRONG_STATE": 3, "PERMISSION_DENIED": 4,
          "UNSUPPORTED_MAJOR": 10}

PROJECT_ID = bytes.fromhex("00112233445566778899aabbccddeeff")
OTHER_PROJECT_ID = bytes.fromhex("ffeeddccbbaa99887766554433221100")
HUB_ID = bytes.fromhex("102132435465768798a9babcbddcedfe")
GAUGE_ID = bytes.fromhex("2031425364758697a8b9cadbecfd0e1f")
BRIDGE_ID = bytes.fromhex("5061728394a5b6c7d8e9fa0b1c2d3e4f")
OTHER_GAUGE_ID = bytes.fromhex("3041526374859607b8c9daebfc0d1e2f")
A_TO_C_ROOT = bytes(range(0x80, 0xA0))
B_TO_C_ROOT = p.sha256(b"obduck/class16/b-to-c-root")
TRANSACTION_1 = bytes(range(0xD0, 0xE0))
TRANSACTION_2 = bytes(range(0xE0, 0xF0))
HUB_BOOT_1 = bytes(range(0xB0, 0xC0))
HUB_BOOT_2 = bytes(range(0xE0, 0xF0))
BRIDGE_BOOT_1 = p.sha256(b"obduck/class16/bridge-boot-1")[:16]
BROADCAST_KEY = p.sha256(b"obduck/class16/broadcast-key")
DICTIONARY_SHA256 = p.sha256(b"obduck/class10/dictionary")
OTHER_DICTIONARY_SHA256 = p.sha256(b"obduck/class16/another-dictionary")
HUB_ACTIVE_REVISION = 7
JOIN_REVISION = 8


def pair_context(root, project_id, first, second):
    low, high = sorted((first, second))
    salt = p.sha256(p.label("OBDuck/pair-root/salt/v1") + project_id + low + high)
    return p.hkdf_extract(salt, root), salt


def join_key(root, prover, verifier, project_id=PROJECT_ID):
    prk, _ = pair_context(root, project_id, prover, verifier)
    return p.hkdf_expand(prk, p.label("OBDuck/pair-root/join-proof/v1") + prover + verifier, 32)


def ctl_key(root, sender, receiver, project_id=PROJECT_ID):
    prk, _ = pair_context(root, project_id, sender, receiver)
    return p.hkdf_expand(prk, p.label("OBDuck/pair-root/ctl/v1") + sender + receiver, 32)


def body_head(kind, prover, verifier, transaction, revision, boot_nonce, project_id=PROJECT_ID, version=VERSION, reserved=0):
    return struct.pack("<BBH", kind, version, reserved) + project_id + prover + verifier + transaction + struct.pack("<I", revision) + boot_nonce


def tag(key, unsigned):
    return p.hmac_sha256(key, p.label(TAG_LABEL) + unsigned)


def join_proof(key, verifier, transaction=TRANSACTION_1, revision=JOIN_REVISION, boot_nonce=HUB_BOOT_1, prover=GAUGE_ID, **kwargs):
    unsigned = body_head(KINDS["JOIN_PROOF"], prover, verifier, transaction, revision, boot_nonce, **kwargs)
    return unsigned + tag(key, unsigned)


def join_accepted(key, transaction=TRANSACTION_1, revision=JOIN_REVISION, boot_nonce=HUB_BOOT_1, active_revision=JOIN_REVISION,
                  dictionary=DICTIONARY_SHA256, broadcast_key=BROADCAST_KEY):
    unsigned = body_head(KINDS["JOIN_ACCEPTED"], GAUGE_ID, HUB_ID, transaction, revision, boot_nonce)
    unsigned += struct.pack("<I", active_revision) + dictionary + broadcast_key
    return unsigned + tag(key, unsigned)


def peer_confirmed(key, transaction=TRANSACTION_1, revision=JOIN_REVISION, boot_nonce=BRIDGE_BOOT_1):
    unsigned = body_head(KINDS["PEER_CONFIRMED"], GAUGE_ID, BRIDGE_ID, transaction, revision, boot_nonce)
    return unsigned + tag(key, unsigned)


def refusal(status, detail):
    return {"answer": "command_result", "status": status, "detail": detail,
            "result": {"request_id": 0, "status": STATUS[status], "detail_code": p.detail_code(detail), "state_revision": 0}}


class Verifier:
    """A (promotes a pending roster member) or B (confirms its pending B-to-C peer)."""

    def __init__(self, role, own_id, root, boot_nonce):
        self.role = role
        self.own_id = own_id
        self.root = root
        self.boot_nonce = boot_nonce
        self.pending = {"device_id": GAUGE_ID, "transaction_id": TRANSACTION_1, "next_revision": JOIN_REVISION}
        self.active = None
        self.active_revision = HUB_ACTIVE_REVISION

    def state(self):
        return {
            "pending": None if self.pending is None else self.pending["transaction_id"].hex(),
            "active_member": None if self.active is None else self.active["transaction_id"].hex(),
            "active_revision": self.active_revision if self.role == "hub" else None,
        }

    def reboot(self, nonce):
        self.boot_nonce = nonce
        self.pending = None

    def receive(self, body, peer_id):
        record = self.active or self.pending
        if record is None or peer_id != record["device_id"]:
            return refusal("PERMISSION_DENIED", "INVALID_IDENTIFIER")
        if len(body) < 2 or body[0] != KINDS["JOIN_PROOF"]:
            return refusal("INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        if body[1] != VERSION:
            return refusal("UNSUPPORTED_MAJOR", "NONE")
        if len(body) != LENGTHS["JOIN_PROOF"]:
            return refusal("INVALID_ARGUMENT", "MALFORMED_PAYLOAD")
        project_id, prover, verifier = body[4:20], body[20:36], body[36:52]
        transaction, revision, boot_nonce = body[52:68], struct.unpack_from("<I", body, 68)[0], body[72:88]
        if prover != peer_id:
            return refusal("PERMISSION_DENIED", "INVALID_IDENTIFIER")
        if project_id != PROJECT_ID or verifier != self.own_id:
            return refusal("INVALID_ARGUMENT", "WRONG_TARGET")
        expected = tag(join_key(self.root, prover, self.own_id), body[:88])
        if not hmac.compare_digest(expected, body[88:]):
            return refusal("PERMISSION_DENIED", "JOIN_PROOF_INVALID")
        if boot_nonce != self.boot_nonce:
            return refusal("WRONG_STATE", "NONE")
        if record["transaction_id"] != transaction or record["next_revision"] != revision:
            return refusal("WRONG_STATE", "TRANSACTION_MISMATCH")
        if self.active is None:
            self.active = self.pending
            self.pending = None
            if self.role == "hub":
                self.active_revision = revision
        key = join_key(self.root, self.own_id, prover)
        if self.role == "hub":
            answer = join_accepted(key, transaction, revision, boot_nonce, self.active_revision)
            kind = "JOIN_ACCEPTED"
        else:
            answer = peer_confirmed(key, transaction, revision, boot_nonce)
            kind = "PEER_CONFIRMED"
        return {"answer": kind, "body_hex": answer.hex()}


def scenario(name, description, verifier, steps):
    out = []
    for step in steps:
        if step[0] == "reboot":
            verifier.reboot(step[1])
            out.append({"op": "reboot", "boot_nonce_hex": step[1].hex(), "state_after": verifier.state()})
            continue
        label, body, peer, note = step
        entry = {"op": "proof", "step": label, "authenticated_peer_hex": peer.hex(), "body_hex": body.hex(),
                 "expect": verifier.receive(body, peer), "state_after": verifier.state()}
        if note:
            entry["note"] = note
        out.append(entry)
    return {"name": name, "description": description, "verifier": verifier.role,
            "verifier_id_hex": verifier.own_id.hex(), "steps": out}


def build_scenarios():
    k_ca = join_key(A_TO_C_ROOT, GAUGE_ID, HUB_ID)
    k_ac = join_key(A_TO_C_ROOT, HUB_ID, GAUGE_ID)
    k_cb = join_key(B_TO_C_ROOT, GAUGE_ID, BRIDGE_ID)
    good = join_proof(k_ca, HUB_ID)
    scenarios = []

    hub = Verifier("hub", HUB_ID, A_TO_C_ROOT, HUB_BOOT_1)
    tampered = bytearray(good)
    tampered[60] ^= 0x01
    tampered_tag = bytearray(good)
    tampered_tag[-1] ^= 0x80
    version_2 = bytearray(good)
    version_2[1] = 2
    doc = scenario("a_promotes_on_a_valid_proof", "Every refusal before the valid proof leaves the member pending. The valid proof promotes it, makes revision 8 active, and is answered JOIN_ACCEPTED with the broadcast key. The same proof again gets the same answer, byte for byte, and changes nothing. After A reboots, the old boot nonce is refused, and a proof naming the new one is answered again.", hub, [
        ("prover_is_not_the_authenticated_peer", join_proof(k_ca, HUB_ID, prover=OTHER_GAUGE_ID), GAUGE_ID, "prover_id must be the device the pairwise ctl session authenticated."),
        ("wrong_kind", join_accepted(k_ca)[:120], GAUGE_ID, "A verifier accepts only JOIN_PROOF."),
        ("version_2", bytes(version_2), GAUGE_ID, None),
        ("one_byte_short", good[:-1], GAUGE_ID, None),
        ("one_byte_long", good + b"\x00", GAUGE_ID, None),
        ("another_project", join_proof(k_ca, HUB_ID, project_id=OTHER_PROJECT_ID), GAUGE_ID, None),
        ("another_verifier", join_proof(k_ca, BRIDGE_ID), GAUGE_ID, None),
        ("tampered_transaction_byte", bytes(tampered), GAUGE_ID, None),
        ("tampered_tag", bytes(tampered_tag), GAUGE_ID, None),
        ("reflected_key", join_proof(k_ac, HUB_ID), GAUGE_ID, "Tagged with the A-to-C direction's key: refused."),
        ("ctl_key_instead_of_join_key", join_proof(ctl_key(A_TO_C_ROOT, GAUGE_ID, HUB_ID), HUB_ID), GAUGE_ID, None),
        ("another_boot_nonce", join_proof(k_ca, HUB_ID, boot_nonce=HUB_BOOT_2), GAUGE_ID, None),
        ("another_transaction", join_proof(k_ca, HUB_ID, transaction=TRANSACTION_2), GAUGE_ID, None),
        ("another_revision", join_proof(k_ca, HUB_ID, revision=9), GAUGE_ID, None),
        ("valid_proof", good, GAUGE_ID, None),
        ("valid_proof_again", good, GAUGE_ID, "A lost JOIN_ACCEPTED is recovered by proving again."),
        ("reboot", HUB_BOOT_2),
        ("old_boot_nonce_after_reboot", good, GAUGE_ID, None),
        ("new_boot_nonce_after_reboot", join_proof(k_ca, HUB_ID, boot_nonce=HUB_BOOT_2), GAUGE_ID, "The member is active and persists across the reboot."),
    ])
    doc["initial"] = {"active_revision": HUB_ACTIVE_REVISION, "boot_nonce_hex": HUB_BOOT_1.hex(),
                      "pending": {"device_id_hex": GAUGE_ID.hex(), "transaction_id_hex": TRANSACTION_1.hex(), "next_revision": JOIN_REVISION,
                                  "pair_root_hex": A_TO_C_ROOT.hex()}}
    scenarios.append(doc)

    hub = Verifier("hub", HUB_ID, A_TO_C_ROOT, HUB_BOOT_1)
    doc = scenario("a_pending_record_does_not_survive_a_reboot", "A pending roster record holds only within the boot that staged it (D-097). After A reboots, C's proof finds no member: the session that would carry it cannot exist, and a runner that delivers it anyway gets INVALID_IDENTIFIER.", hub, [
        ("reboot", HUB_BOOT_2),
        ("proof_after_reboot", join_proof(k_ca, HUB_ID, boot_nonce=HUB_BOOT_2), GAUGE_ID, None),
    ])
    doc["initial"] = {"active_revision": HUB_ACTIVE_REVISION, "boot_nonce_hex": HUB_BOOT_1.hex(),
                      "pending": {"device_id_hex": GAUGE_ID.hex(), "transaction_id_hex": TRANSACTION_1.hex(), "next_revision": JOIN_REVISION,
                                  "pair_root_hex": A_TO_C_ROOT.hex()}}
    scenarios.append(doc)

    bridge = Verifier("bridge", BRIDGE_ID, B_TO_C_ROOT, BRIDGE_BOOT_1)
    proof_b = join_proof(k_cb, BRIDGE_ID, boot_nonce=BRIDGE_BOOT_1)
    wrong_root = join_proof(join_key(A_TO_C_ROOT, GAUGE_ID, BRIDGE_ID), BRIDGE_ID, boot_nonce=BRIDGE_BOOT_1)
    doc = scenario("b_confirms_its_peer", "B promotes its pending B-to-C peer on a proof under the B-to-C root, and answers PEER_CONFIRMED. A proof keyed from the A-to-C root is refused: each edge has its own root.", bridge, [
        ("keyed_from_the_a_to_c_root", wrong_root, GAUGE_ID, None),
        ("valid_proof", proof_b, GAUGE_ID, None),
    ])
    doc["initial"] = {"boot_nonce_hex": BRIDGE_BOOT_1.hex(),
                      "pending": {"device_id_hex": GAUGE_ID.hex(), "transaction_id_hex": TRANSACTION_1.hex(), "next_revision": JOIN_REVISION,
                                  "pair_root_hex": B_TO_C_ROOT.hex()}}
    scenarios.append(doc)
    return scenarios


def build_prover_cases():
    """C's verdict on each answer to its JOIN_PROOF of TRANSACTION_1 at revision 8, A boot 1."""
    k_ac = join_key(A_TO_C_ROOT, HUB_ID, GAUGE_ID)
    k_ca = join_key(A_TO_C_ROOT, GAUGE_ID, HUB_ID)
    k_bc = join_key(B_TO_C_ROOT, BRIDGE_ID, GAUGE_ID)
    good = join_accepted(k_ac)
    tampered = bytearray(good)
    tampered[130] ^= 0x01
    return {
        "proof_sent": join_proof(k_ca, HUB_ID).hex(),
        "own_dictionary_sha256_hex": DICTIONARY_SHA256.hex(),
        "cases": [
            {"name": "accepted", "body_hex": good.hex(), "verdict": "accept",
             "note": "C stores broadcast_key only now, and becomes PROVISIONED."},
            {"name": "tampered_broadcast_key", "body_hex": bytes(tampered).hex(), "verdict": "ignore"},
            {"name": "tagged_with_the_reflected_key", "body_hex": join_accepted(k_ca).hex(), "verdict": "ignore"},
            {"name": "another_transaction", "body_hex": join_accepted(k_ac, transaction=TRANSACTION_2).hex(), "verdict": "ignore"},
            {"name": "another_boot_nonce", "body_hex": join_accepted(k_ac, boot_nonce=HUB_BOOT_2).hex(), "verdict": "ignore",
             "note": "Every field before active_revision must equal the proof's."},
            {"name": "active_revision_below_the_join_revision", "body_hex": join_accepted(k_ac, active_revision=7).hex(), "verdict": "ignore"},
            {"name": "active_revision_above_the_join_revision", "body_hex": join_accepted(k_ac, active_revision=9).hex(), "verdict": "accept",
             "note": "A Hub of a higher revision is joined when the dictionary matches (D-084)."},
            {"name": "another_dictionary", "body_hex": join_accepted(k_ac, dictionary=OTHER_DICTIONARY_SHA256).hex(), "verdict": "out_of_sync",
             "note": "C keeps no broadcast key and shows that it needs provisioning, as for a ProjectBeacon of another dictionary."},
            {"name": "one_byte_short", "body_hex": good[:-1].hex(), "verdict": "ignore"},
            {"name": "peer_confirmed_from_b", "from": "bridge", "body_hex": peer_confirmed(k_bc).hex(), "verdict": "accept",
             "note": "Against C's proof to B (TRANSACTION_1, revision 8, B's boot nonce)."},
        ],
    }


def build_exact():
    k_ca = join_key(A_TO_C_ROOT, GAUGE_ID, HUB_ID)
    k_ac = join_key(A_TO_C_ROOT, HUB_ID, GAUGE_ID)
    k_cb = join_key(B_TO_C_ROOT, GAUGE_ID, BRIDGE_ID)
    k_bc = join_key(B_TO_C_ROOT, BRIDGE_ID, GAUGE_ID)
    out = []
    for name, key_name, body in (
            ("join_proof_to_a", "join_c_to_a", join_proof(k_ca, HUB_ID)),
            ("join_accepted", "join_a_to_c", join_accepted(k_ac)),
            ("join_proof_to_b", "join_c_to_b", join_proof(k_cb, BRIDGE_ID, boot_nonce=BRIDGE_BOOT_1)),
            ("peer_confirmed", "join_b_to_c", peer_confirmed(k_bc))):
        out.append({"name": name, "key": key_name, "length": len(body), "unsigned_hex": body[:-TAG_BYTES].hex(),
                    "tag_hex": body[-TAG_BYTES:].hex(), "body_hex": body.hex()})
    return out


def build():
    keys = {
        "join_c_to_a": join_key(A_TO_C_ROOT, GAUGE_ID, HUB_ID),
        "join_a_to_c": join_key(A_TO_C_ROOT, HUB_ID, GAUGE_ID),
        "join_c_to_b": join_key(B_TO_C_ROOT, GAUGE_ID, BRIDGE_ID),
        "join_b_to_c": join_key(B_TO_C_ROOT, BRIDGE_ID, GAUGE_ID),
    }
    document = {
        "spec": "OBDuck wire-format class 16: V1 join proof v1",
        "wire_format_class": 16,
        "source": "docs/14-wire-format.md § V1 join proof — frozen; docs/16-v1-wireless-provisioning.md § 5; D-044, D-097, D-098",
        "generated_by": "tools/vectors/gen_join_v1.py (run with --check to compare; tools/tests/test_v1_vectors.py recomputes every key with cryptography and every tag with hmac)",
        "key_material_warning": "Every key and identifier here is a public test pattern. None may appear in a product image (D-060).",
        "how_to_run": {
            "keys": "Join-proof keys from the frozen pair-root KDF (class 7): join_proof(prover, verifier) of the edge's root.",
            "bodies": "The JOIN body is the whole CtlEnvelope.body of message type 10, JOIN, critical, on the pairwise ctl session between C and the verifier. tag = HMAC-SHA256(key, ASCII(\"OBDuck/join/v1\") || 0x00 || unsigned).",
            "scenarios": "Hub and Bridge firmware run the verifier from `initial`: each proof step delivers body_hex as if from the authenticated pairwise peer named, and the verifier answers with exactly body_hex of the expected JOIN_ACCEPTED or PEER_CONFIRMED, or with a CommandResult (CtlMessageType 4) of the status and detail named; its result carries their numbers, from constants.status_codes and constants.detail_codes (docs/17's registries). state_after is compared after each step.",
            "prover": "Gauge firmware: having sent proof_sent, C gives each answer the verdict shown: accept, ignore (and keep proving), or out_of_sync.",
        },
        "constants": {"kinds": KINDS, "version": VERSION, "lengths": LENGTHS, "tag_bytes": TAG_BYTES, "tag_label_ascii": TAG_LABEL,
                      "status_codes": STATUS, "detail_codes": p.V1_DETAIL_CODES},
        "fixture": {
            "project_id_hex": PROJECT_ID.hex(), "hub_id_hex": HUB_ID.hex(), "gauge_id_hex": GAUGE_ID.hex(), "bridge_id_hex": BRIDGE_ID.hex(),
            "a_to_c_root_hex": A_TO_C_ROOT.hex(), "b_to_c_root_hex": B_TO_C_ROOT.hex(),
            "transaction_id_hex": TRANSACTION_1.hex(), "join_revision": JOIN_REVISION,
            "hub_boot_nonce_hex": HUB_BOOT_1.hex(), "bridge_boot_nonce_hex": BRIDGE_BOOT_1.hex(),
            "broadcast_key_hex": BROADCAST_KEY.hex(), "dictionary_sha256_hex": DICTIONARY_SHA256.hex(),
        },
        "keys": {name + "_hex": value.hex() for name, value in keys.items()},
        "bodies": build_exact(),
        "scenarios": build_scenarios(),
        "prover": build_prover_cases(),
    }
    return {FILE_NAME: document}


def main(argv=None):
    return p.main_for(build, [FILE_NAME], argv)


if __name__ == "__main__":
    sys.exit(main())
