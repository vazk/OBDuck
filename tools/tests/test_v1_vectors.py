"""The V1 vector corpora: classes 10, 11, 12 and 16 (D-096, D-097).

Two checks, deliberately independent of each other:

1. **The generator still makes the committed file.** Each generator under `tools/vectors/`
   runs with `--check`. A hand edit to a vector, or a generator change that was not
   regenerated, fails here. The last corpora lost their generators; these cannot.
2. **Every byte is recomputed by other code.** The generators use standard-library
   primitives, including a ChaCha20-Poly1305 written out from RFC 8439. The checks below use
   `cryptography` for HKDF, HMAC and ChaCha20-Poly1305, `hashlib` for SHA-256 and SHA-512,
   and their own SRP6a arithmetic, and share no code with the generators. They also tie the
   SRP group to the vendored `esp_srp.c` itself.

Each check is also run on a copy of the corpus with one value changed, and must fail there:
a check that cannot fail proves nothing.
"""

import copy
import hashlib
import hmac as std_hmac
import json
import os
import re
import struct
import unittest

import support

from cryptography.exceptions import InvalidTag
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives import hmac as crypto_hmac
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.kdf.hkdf import HKDFExpand

from vectors import gen_bootstrap_v1, gen_envelopes_v1, gen_join_v1

ESP_SRP_C = os.path.join(support.REPO_ROOT, "lib_firmware", "third_party", "esp_srp", "src", "esp_srp.c")
DOCS_17 = os.path.join(support.REPO_ROOT, "docs", "17-mvp-usb-protocol.md")

# D-097's twelve detail names, in the order it lists them; docs/17 numbers them 28 to 39 (D-098).
D097_DETAILS = ["ENVELOPE_AUTH_FAILED", "CHALLENGE_UNKNOWN", "CHALLENGE_EXPIRED", "DEADLINE_EXPIRED",
                "DEADLINE_TOO_FAR", "STATE_REVISION_MISMATCH", "REVISION_CONFLICT", "TRANSACTION_CONFLICT",
                "MEMBER_CONFLICT", "BASE_CONFIGURATION_MISMATCH", "ALREADY_APPLIED", "JOIN_PROOF_INVALID"]


def load(name):
    with open(os.path.join(support.VECTORS, name), "r", encoding="utf-8") as handle:
        return json.load(handle)


def h(text):
    return bytes.fromhex(text)


# ---------------------------------------------------------------------------------------------
# Independent primitives (cryptography and hashlib only)
# ---------------------------------------------------------------------------------------------

def extract(salt, ikm):
    mac = crypto_hmac.HMAC(salt, hashes.SHA256())
    mac.update(ikm)
    return mac.finalize()


def expand(prk, info, length):
    return HKDFExpand(algorithm=hashes.SHA256(), length=length, info=info).derive(prk)


def lbl(text):
    return text.encode("ascii") + b"\x00"


def seal(key, nonce, aad, plaintext):
    return ChaCha20Poly1305(key).encrypt(nonce, plaintext, aad)


def opens(key, nonce, aad, sealed):
    try:
        return ChaCha20Poly1305(key).decrypt(nonce, sealed, aad)
    except InvalidTag:
        return None


def H512(*parts):
    digest = hashlib.sha512()
    for part in parts:
        digest.update(part)
    return digest.digest()


def be(value, length=None):
    if length is None:
        length = max(1, (value.bit_length() + 7) // 8) if value else 0
    return value.to_bytes(length, "big")


def esp_srp_group():
    """N and g read out of the vendored esp_srp.c, so the vectors are pinned to that file."""
    with open(ESP_SRP_C, "r", encoding="utf-8") as handle:
        source = handle.read()
    block = source[source.index("N_3072[] = {"):source.index("};", source.index("N_3072[] = {"))]
    n_bytes = bytes(int(value, 16) for value in re.findall(r"0x([0-9A-Fa-f]{2})", block))
    g_line = re.search(r"g_3072\[\] = \{ (\d+) \}", source)
    return int.from_bytes(n_bytes, "big"), int(g_line.group(1)), n_bytes


class Srp:
    def __init__(self, n, g, identity):
        self.n, self.g, self.identity = n, g, identity
        self.pad = lambda data: data.rjust(384, b"\x00")
        self.k = int.from_bytes(H512(be(n, 384), self.pad(be(g))), "big")

    def x(self, code, salt):
        return int.from_bytes(H512(salt, H512(self.identity, b":", code)), "big")

    def proofs(self, salt, a_bytes, b_min, key):
        xor = bytes(i ^ j for i, j in zip(H512(be(self.n, 384)), H512(self.pad(be(self.g)))))
        m1 = H512(xor, H512(self.identity), salt, a_bytes, b_min, key)
        return m1, H512(a_bytes, m1, key)


# ---------------------------------------------------------------------------------------------
# Class 12
# ---------------------------------------------------------------------------------------------

def header12(kind, session_id, seq, index, total, major=1, minor=0, magic=0xA8):
    return struct.pack("<BBBB8sHBB", magic, major, minor, kind, session_id, seq, index, total)


def fragments12(kind, session_id, seq, message):
    total = -(-len(message) // 234)
    return [header12(kind, session_id, seq, i, total) + message[i * 234:(i + 1) * 234] for i in range(total)]


def nonce12(direction, seq):
    return bytes([direction, 0, 0]) + struct.pack("<I", seq) + bytes(5)


def schedule12(labels, session_id, suite, salt, a_bytes, b_padded, m1, m2, key):
    th = hashlib.sha256(lbl(labels["transcript"]) + session_id + bytes([suite]) + salt + a_bytes + b_padded + m1 + m2).digest()
    prk = extract(th, key)
    return th, prk, expand(prk, lbl(labels["console_to_device"]), 32), expand(prk, lbl(labels["device_to_console"]), 32)


def check_class12(test, doc):
    n, g, n_bytes = esp_srp_group()
    test.assertEqual(h(doc["srp"]["group"]["N_hex"]), n_bytes, "N is not esp_srp.c's N_3072")
    test.assertEqual(doc["srp"]["group"]["g"], g)
    identity = doc["srp"]["group"]["identity_ascii"].encode("ascii")
    srp = Srp(n, g, identity)
    test.assertEqual(h(doc["srp"]["group"]["k_hex"]), be(srp.k, 64))
    constants = doc["constants"]
    labels = constants["labels_ascii"]
    kinds = constants["kinds"]

    for case in doc["srp"]["cases"]:
        salt, code = h(case["salt_hex"]), case["code_ascii"].encode("ascii")
        a, b = int(case["a_hex"], 16), int(case["b_hex"], 16)
        x = srp.x(code, salt)
        v = pow(g, x, n)
        big_a = pow(g, a, n)
        big_b = (srp.k * v + pow(g, b, n)) % n
        a_bytes, b_min = be(big_a, 384), be(big_b)
        u = int.from_bytes(H512(srp.pad(a_bytes), srp.pad(b_min)), "big")
        s_server = pow(big_a * pow(v, u, n) % n, b, n)
        s_client = pow((big_b - srp.k * pow(g, x, n)) % n, a + u * x, n)
        test.assertEqual(s_server, s_client, case["name"])
        key = H512(be(s_server))
        m1, m2 = srp.proofs(salt, a_bytes, b_min, key)
        expected = {"x_hex": be(x, 64), "verifier_min_hex": be(v), "A_hex": a_bytes, "B_hex": be(big_b, 384),
                    "B_min_hex": b_min, "u_hex": be(u, 64), "S_min_hex": be(s_server), "K_hex": key, "M1_hex": m1, "M2_hex": m2}
        for name, value in expected.items():
            test.assertEqual(h(case[name]), value, "{0}.{1}".format(case["name"], name))
        test.assertEqual(case["B_min_length"], len(b_min))
        test.assertEqual(case["S_min_length"], len(be(s_server)))
    by_name = {case["name"]: case for case in doc["srp"]["cases"]}
    test.assertEqual(by_name["b_min_383_bytes"]["B_min_length"], 383)
    test.assertLess(by_name["s_leading_zero"]["S_min_length"], 384)
    test.assertEqual(by_name["salt_leading_zero"]["salt_hex"][:2], "00")

    main = by_name["main"]
    wrong = doc["srp"]["wrong_code"]
    salt = h(main["salt_hex"])
    x_wrong = srp.x(wrong["typed_code_ascii"].encode("ascii"), salt)
    big_b = int(main["B_hex"], 16)
    a = int(main["a_hex"], 16)
    u = int(main["u_hex"], 16)
    key_wrong = H512(be(pow((big_b - srp.k * pow(g, x_wrong, n)) % n, a + u * x_wrong, n)))
    m1_wrong, _ = srp.proofs(salt, h(main["A_hex"]), h(main["B_min_hex"]), key_wrong)
    test.assertEqual(h(wrong["M1_hex"]), m1_wrong)
    test.assertNotEqual(m1_wrong, h(main["M1_hex"]))

    anchor = doc["srp"]["external_anchor"]
    anchor_srp = Srp(n, g, anchor["identity_ascii"].encode("ascii"))
    v_anchor = pow(g, anchor_srp.x(anchor["password_ascii"].encode("ascii"), h(anchor["salt_hex"])), n)
    test.assertEqual(h(anchor["verifier_min_hex"]), be(v_anchor))
    test.assertEqual(h(anchor["B_min_hex"]), be((srp.k * v_anchor + pow(g, int(anchor["b_hex"], 16), n)) % n))
    test_srp_c = os.path.join(os.environ.get("IDF_PATH", ""), "components", "protocomm", "test_apps", "main", "test_srp.c")
    if os.path.isfile(test_srp_c):
        with open(test_srp_c, "r", encoding="utf-8") as handle:
            source = handle.read()
        block = source[source.index("sec2_verifier[] = {"):source.index("};", source.index("sec2_verifier[] = {"))]
        test.assertEqual(bytes(int(v, 16) for v in re.findall(r"0x([0-9a-fA-F]{2})", block)), be(v_anchor))

    for case in doc["srp"]["code_draw"]["cases"]:
        expected = None if case["u32"] >= 4200000000 else "{0:08d}".format(case["u32"] % 100000000)
        test.assertEqual(case["code_ascii"], expected)

    session_id = h(constants["visual_identifier"]["session_id_hex"])
    test.assertEqual(constants["visual_identifier"]["shown"], session_id[:2].hex().upper())
    schedules = {}
    for entry in doc["key_schedule"]:
        case = by_name[entry["srp_case"]]
        th, prk, c2d, d2c = schedule12(labels, h(entry["session_id_hex"]), entry["suite"], h(case["salt_hex"]), h(case["A_hex"]),
                                       h(case["B_hex"]), h(case["M1_hex"]), h(case["M2_hex"]), h(case["K_hex"]))
        test.assertEqual((h(entry["TH_hex"]), h(entry["prk_hex"]), h(entry["k_c2d_hex"]), h(entry["k_d2c_hex"])), (th, prk, c2d, d2c), entry["srp_case"])
        schedules[entry["srp_case"]] = {"k_c2d": c2d, "k_d2c": d2c}

    for frame in doc["frames"]:
        test.assertEqual([h(x) for x in frame["frames_hex"]], fragments12(kinds[frame["kind"]], session_id, frame["seq"], h(frame["message_hex"])), frame["name"])
    discovery = h(doc["frames"][0]["message_hex"])
    test.assertEqual(discovery[:8], struct.pack("<BBBBI", constants["suite"], 3, 120, len(discovery) - 8, 0))

    sealed = doc["sealed"]
    keys = schedules[sealed["keys_from_srp_case"]]
    for case in sealed["cases"]:
        direction = 1 if case["direction"] == "console_to_device" else 2
        aad = header12(kinds["SEALED"], session_id, case["seq"], 0, 1)[:14]
        test.assertEqual(h(case["nonce_hex"]), nonce12(direction, case["seq"]))
        test.assertEqual(h(case["aad_hex"]), aad)
        out = seal(keys[case["key"]], nonce12(direction, case["seq"]), aad, h(case["inner_hex"]))
        test.assertEqual(h(case["sealed_hex"]), out, case["name"])
        test.assertEqual([h(x) for x in case["frames_hex"]], fragments12(kinds["SEALED"], session_id, case["seq"], out), case["name"])
        inner = h(case["inner_hex"])
        if inner[0] == 0x01:
            magic_0, magic_1, major, _, _, _, _, length = struct.unpack_from("<BBBBHHII", inner, 1)
            test.assertEqual((magic_0, magic_1, major), (0x4F, 0x44, 1))
            test.assertEqual(len(inner), 17 + length)
            if "usb_payload" in case:
                test.assertEqual(inner[17:], h(case["usb_payload"]["payload_hex"]))
    chunk = [case for case in sealed["cases"] if case["name"] == "product_record_write_provision_chunk_1024"][0]
    test.assertEqual(len(chunk["frames_hex"]), 5)

    for case in doc["fragmentation"]["sender"]:
        if case["frag_total"] is None:
            test.assertGreater(case["message_length"], constants["max_message_bytes"])
            continue
        test.assertEqual(case["frag_total"], -(-case["message_length"] // 234))
        test.assertEqual(sum(case["fragment_lengths"]), case["message_length"])
        test.assertTrue(all(length == 234 for length in case["fragment_lengths"][:-1]))
    for case in doc["fragmentation"]["malformed"]:
        frame = h(case["frame_hex"])
        bad = (len(frame) < 16 or len(frame) > 250 or frame[15] == 0 or frame[15] > 10 or frame[14] >= frame[15]
               or len(frame) == 16 or (frame[14] < frame[15] - 1 and len(frame) - 16 != 234))
        test.assertTrue(bad, case["name"])

    check_scenarios12(test, doc, srp, n, g, labels, kinds)


def check_scenarios12(test, doc, srp, n, g, labels, kinds):
    """Recompute every frame the device sends in every scenario, from the device's draws."""
    suite = doc["constants"]["suite"]
    for scenario in doc["scenarios"]:
        device = scenario["device"]
        session_id, salt, code = h(device["session_id_hex"]), h(device["salt_hex"]), device["code_ascii"].encode("ascii")
        v = pow(g, srp.x(code, salt), n)
        draws = [int(x, 16) for x in device["b_draws_hex"]]
        attempt = None
        keys = None
        answered = {}
        for step in scenario["steps"]:
            frames_in = [h(x) for x in step["in"]]
            frames_out = [h(x) for x in step["out"]]
            if not frames_out:
                continue
            seq = struct.unpack_from("<H", frames_out[0], 12)[0]
            kind = frames_out[0][3]
            message = b"".join(frame[16:] for frame in frames_out)
            if seq in answered:
                test.assertEqual(frames_out, answered[seq], "{0}/{1}: a repeated seq must get the cached frames".format(scenario["name"], step["step"]))
                continue
            request = b"".join(frame[16:] for frame in sorted(frames_in, key=lambda f: f[14]))
            if kind == kinds["PAKE_CHALLENGE"]:
                b = draws.pop(0)
                a_bytes = request[1:385]
                big_b = (srp.k * v + pow(g, b, n)) % n
                expected = salt + be(big_b, 384)
                u = int.from_bytes(H512(a_bytes, be(big_b, 384)), "big")
                key = H512(be(pow(int.from_bytes(a_bytes, "big") * pow(v, u, n) % n, b, n)))
                attempt = (a_bytes, big_b, key)
            elif kind == kinds["PAKE_CONFIRM"]:
                a_bytes, big_b, key = attempt
                m1, m2 = srp.proofs(salt, a_bytes, be(big_b), key)
                test.assertEqual(request[:64], m1, "{0}/{1}".format(scenario["name"], step["step"]))
                expected = m2
                _, _, c2d, d2c = schedule12(labels, session_id, suite, salt, a_bytes, be(big_b, 384), m1, m2, key)
                keys = (c2d, d2c)
            elif kind == kinds["PAKE_REJECT"]:
                expected = message
                test.assertIn(message[0], doc["constants"]["reject_reasons"].values())
            elif kind == kinds["SEALED"]:
                aad_in = frames_in[0][:14]
                inner = opens(keys[0], nonce12(1, seq), aad_in, request)
                test.assertIsNotNone(inner, "{0}/{1}: the request must open under k_c2d".format(scenario["name"], step["step"]))
                reply = b"\x00" + struct.pack("<H", 2 if not inner else 1)
                expected = seal(keys[1], nonce12(2, seq), header12(kinds["SEALED"], session_id, seq, 0, 1)[:14], reply)
            else:
                test.fail("unexpected kind {0} in {1}".format(kind, scenario["name"]))
            test.assertEqual(frames_out, fragments12(kind, session_id, seq, expected), "{0}/{1}".format(scenario["name"], step["step"]))
            answered[seq] = frames_out


# ---------------------------------------------------------------------------------------------
# Classes 10 and 11
# ---------------------------------------------------------------------------------------------

def check_kdf(test, kdf, salt_label_key, id_keys, ikm_key, outputs):
    inputs = kdf["inputs"]
    labels = kdf["labels_ascii"]
    salt = hashlib.sha256(lbl(labels[salt_label_key]) + h(inputs["project_id_hex"]) + h(inputs[id_keys])).digest()
    prk = extract(salt, h(inputs[ikm_key]))
    test.assertEqual(h(kdf["expected"]["salt_hex"]), salt)
    test.assertEqual(h(kdf["expected"]["prk_hex"]), prk)
    keys = {}
    for name in outputs:
        keys[name] = expand(prk, lbl(labels[name]), 32)
        test.assertEqual(h(kdf["expected"][name + "_hex"]), keys[name], name)
    return keys


def pb_fields(data):
    fields = []
    index = 0
    while index < len(data):
        key, index = varint(data, index)
        if key & 7 == 0:
            value, index = varint(data, index)
        elif key & 7 == 2:
            length, index = varint(data, index)
            value = data[index:index + length]
            index += length
        else:
            raise ValueError("wire type")
        fields.append(key >> 3)
    return fields


def varint(data, index):
    shift = value = 0
    while True:
        byte = data[index]
        index += 1
        value |= (byte & 0x7F) << shift
        if byte < 0x80:
            return value, index
        shift += 7


def envelope_header(purpose, direction, kind, length, project_id, target_id, nonce):
    return struct.pack("<BBBBBBH", 0xAE, 1, 0, purpose, direction, kind, length) + project_id + target_id + nonce


def check_envelopes(test, doc, keys, fixture_keys):
    for entry in doc["envelopes"]:
        body = h(entry["body"]["body_hex"])
        numbers = pb_fields(body)
        test.assertEqual(numbers, sorted(set(numbers)), "{0}: fields once each, ascending".format(entry["name"]))
        head = envelope_header(entry["purpose"], entry["direction"], entry["kind"], len(body), h(entry["project_id_hex"]),
                               h(entry["target_id_hex"]), h(entry["nonce_hex"]))
        test.assertEqual(h(entry["header_hex"]), head, entry["name"])
        out = seal(keys[entry["key"]], h(entry["nonce_hex"]), head, body)
        test.assertEqual(h(entry["ciphertext_hex"]) + h(entry["tag_hex"]), out, entry["name"])
        test.assertEqual(h(entry["envelope_hex"]), head + out, entry["name"])
        test.assertEqual(entry["envelope_length"], len(head + out))
        test.assertLessEqual(len(body), 512)


def check_envelope_scenarios(test, scenarios, keys, fixture_keys, project_id, target_of_purpose):
    request_key = {1: "roster_c2h", 2: "runtime_c2h", 3: "mgmt_c2d"}
    for scenario in scenarios:
        for step in scenario["steps"]:
            if step["op"] != "request" or "body" not in step:
                continue
            data = h(step["envelope_hex"])
            key = keys.get(step["sealed_with"]) or fixture_keys.get(step["sealed_with"])
            test.assertIsNotNone(key, "{0}/{1}: unknown key {2}".format(scenario["name"], step["step"], step["sealed_with"]))
            body = h(step["body"]["body_hex"])
            purpose, direction, kind, length = data[3], data[4], data[5], struct.unpack_from("<H", data, 6)[0]
            head = struct.pack("<BBBBBBH", data[0], data[1], data[2], step["purpose"], step["direction"], step["kind"], len(body)) + data[8:40] + h(step["nonce_hex"])
            rebuilt = head + seal(key, h(step["nonce_hex"]), head, body)
            if "tampered_offset" in step:
                rebuilt = bytearray(rebuilt)
                rebuilt[step["tampered_offset"]] ^= step["tampered_xor"]
                rebuilt = bytes(rebuilt)
            test.assertEqual(data, rebuilt, "{0}/{1}".format(scenario["name"], step["step"]))
            test.assertEqual((purpose, direction, kind, length), (step["purpose"], step["direction"], step["kind"], len(body)))
            expect = step["expect"]
            if expect.get("answer") == "plain_command_result" and expect["detail"] == "ENVELOPE_AUTH_FAILED":
                right = keys[request_key[purpose]]
                test.assertIsNone(opens(right, data[40:52], data[:52], data[52:]),
                                  "{0}/{1}: refused as unauthenticated, but it opens".format(scenario["name"], step["step"]))
            if expect.get("answer") == "sealed" and data[8:24] == project_id and data[24:40] == target_of_purpose:
                test.assertEqual(opens(keys[request_key[purpose]], data[40:52], data[:52], data[52:]), body,
                                 "{0}/{1}: accepted, so it must open".format(scenario["name"], step["step"]))


def docs17_detail_registry():
    """docs/17 § Refusal codes' numbered detail table, as {name: code}."""
    with open(DOCS_17, "r", encoding="utf-8") as handle:
        text = handle.read()
    start = text.index("### Refusal codes")
    section = text[start:text.index("\n## ", start)]
    rows = {}
    for code, name in re.findall(r"^\| (\d+) \| `([A-Z_]+)` \|", section, re.MULTILINE):
        if name in rows:
            raise AssertionError("docs/17 lists {0} twice".format(name))
        rows[name] = int(code)
    return rows


def answers_of(step):
    expect = step.get("expect") or {}
    return expect["one_of"] if "one_of" in expect else [expect]


def check_answer_codes(test, doc, scenarios):
    """Every answer's numbers are the registry's, every OK is NONE, and ALREADY_APPLIED is never sent (D-098)."""
    statuses = doc["constants"]["status_codes"]
    details = doc["constants"]["detail_codes"]
    for scenario in scenarios:
        for step in scenario["steps"]:
            for answer in answers_of(step):
                if "status" not in answer:
                    continue
                where = "{0}/{1}".format(scenario["name"], step.get("step"))
                status, detail = answer["status"], answer["detail"]
                test.assertNotEqual(detail, "ALREADY_APPLIED", where + ": ALREADY_APPLIED is never sent")
                if status == "OK":
                    test.assertEqual(detail, "NONE", where + ": every OK carries detail NONE")
                carried = answer.get("result") or answer.get("body", {}).get("result") or answer.get("body")
                test.assertIsNotNone(carried, where)
                test.assertEqual(carried.get("status"), statuses[status], where + ": status number")
                test.assertEqual(carried.get("detail_code"), details[detail], where + ": detail_code number")
                if answer.get("body", {}).get("already_applied"):
                    test.assertEqual(status, "OK", where + ": already_applied on a refusal")


def check_class10(test, doc):
    keys = check_kdf(test, doc["kdf"], "salt", "hub_id_hex", "project_admin_key_hex",
                     ["roster_c2h", "roster_h2c", "runtime_c2h", "runtime_h2c"])
    fixture_keys = {"bridge_key": h(doc["fixture"]["bridge_key_hex"])}
    check_envelopes(test, doc, keys, fixture_keys)
    project_id, hub_id = h(doc["fixture"]["project_id_hex"]), h(doc["fixture"]["hub_id_hex"])
    check_envelope_scenarios(test, doc["roster_scenarios"] + doc["runtime_scenarios"], keys, fixture_keys, project_id, hub_id)
    check_answer_codes(test, doc, doc["roster_scenarios"] + doc["runtime_scenarios"])
    steps = {step.get("step"): step for scenario in doc["roster_scenarios"] for step in scenario["steps"]}
    exact = {entry["name"]: h(entry["body"]["body_hex"]) for entry in doc["envelopes"]}
    test.assertEqual(exact["roster_result_already_applied"][-2:], b"\x38\x01", "already_applied is RosterResult field 7")
    test.assertNotIn(4, pb_fields(exact["roster_result_already_applied"]), "an OK carries detail NONE, omitted")
    for name in ("restage_identical", "abort_transaction_2_again"):
        test.assertTrue(steps[name]["expect"]["body"]["already_applied"], name)
    test.assertFalse(steps["abort_transaction_2"]["expect"]["body"]["already_applied"])


def check_class11(test, doc):
    keys = check_kdf(test, doc["kdf"], "salt", "device_id_hex", "device_management_root_hex", ["mgmt_c2d", "mgmt_d2c"])
    fixture = doc["fixture"]
    other_root = bytes(range(0xC0, 0xE0))
    other_id = bytes.fromhex("3041526374859607b8c9daebfc0d1e2f")
    other_salt = hashlib.sha256(lbl("OBDuck/device-management/salt/v1") + h(fixture["project_id_hex"]) + other_id).digest()
    other_key = expand(extract(other_salt, other_root), lbl("OBDuck/device-management/console-to-device/v1"), 32)
    check_envelopes(test, doc, keys, {})
    check_envelope_scenarios(test, doc["scenarios"], keys, {"mgmt_c2d_of_another_device": other_key},
                             h(fixture["project_id_hex"]), h(fixture["gauge_id_hex"]))
    check_answer_codes(test, doc, doc["scenarios"])
    again = [step for scenario in doc["scenarios"] for step in scenario["steps"] if step.get("step") == "same_transaction_again"]
    test.assertEqual(len(again), 1)
    expect = again[0]["expect"]
    test.assertEqual((expect["status"], expect["detail"]), ("OK", "NONE"))
    test.assertEqual(expect["body"]["detail_code"], 0)
    test.assertTrue(expect["body"]["already_applied"])
    exact = {entry["name"]: h(entry["body"]["body_hex"]) for entry in doc["envelopes"]}
    test.assertEqual(exact["management_result_already_applied"][-2:], b"\x30\x01", "already_applied is ManagementResult field 6")
    test.assertNotIn(4, pb_fields(exact["management_result_already_applied"]), "an OK carries detail NONE, omitted")


# ---------------------------------------------------------------------------------------------
# Class 16
# ---------------------------------------------------------------------------------------------

def join_key(root, project_id, prover, verifier):
    low, high = sorted((prover, verifier))
    salt = hashlib.sha256(lbl("OBDuck/pair-root/salt/v1") + project_id + low + high).digest()
    return expand(extract(salt, root), lbl("OBDuck/pair-root/join-proof/v1") + prover + verifier, 32)


def join_tag(key, label, unsigned):
    return std_hmac.new(key, lbl(label) + unsigned, hashlib.sha256).digest()


def check_class16(test, doc):
    fixture = doc["fixture"]
    project_id = h(fixture["project_id_hex"])
    hub, gauge, bridge = h(fixture["hub_id_hex"]), h(fixture["gauge_id_hex"]), h(fixture["bridge_id_hex"])
    a_c, b_c = h(fixture["a_to_c_root_hex"]), h(fixture["b_to_c_root_hex"])
    keys = {
        "join_c_to_a": join_key(a_c, project_id, gauge, hub),
        "join_a_to_c": join_key(a_c, project_id, hub, gauge),
        "join_c_to_b": join_key(b_c, project_id, gauge, bridge),
        "join_b_to_c": join_key(b_c, project_id, bridge, gauge),
    }
    for name, value in keys.items():
        test.assertEqual(h(doc["keys"][name + "_hex"]), value, name)
    label = doc["constants"]["tag_label_ascii"]
    lengths = doc["constants"]["lengths"]
    kinds = doc["constants"]["kinds"]
    transaction, revision = h(fixture["transaction_id_hex"]), fixture["join_revision"]

    def head(kind, verifier, boot):
        return struct.pack("<BBH", kinds[kind], 1, 0) + project_id + gauge + verifier + transaction + struct.pack("<I", revision) + boot

    expected = {
        "join_proof_to_a": head("JOIN_PROOF", hub, h(fixture["hub_boot_nonce_hex"])),
        "join_accepted": head("JOIN_ACCEPTED", hub, h(fixture["hub_boot_nonce_hex"])) + struct.pack("<I", revision)
        + h(fixture["dictionary_sha256_hex"]) + h(fixture["broadcast_key_hex"]),
        "join_proof_to_b": head("JOIN_PROOF", bridge, h(fixture["bridge_boot_nonce_hex"])),
        "peer_confirmed": head("PEER_CONFIRMED", bridge, h(fixture["bridge_boot_nonce_hex"])),
    }
    names = {"join_proof_to_a": "JOIN_PROOF", "join_accepted": "JOIN_ACCEPTED", "join_proof_to_b": "JOIN_PROOF", "peer_confirmed": "PEER_CONFIRMED"}
    bodies = {}
    for entry in doc["bodies"]:
        unsigned = expected[entry["name"]]
        body = unsigned + join_tag(keys[entry["key"]], label, unsigned)
        test.assertEqual(h(entry["body_hex"]), body, entry["name"])
        test.assertEqual(len(body), lengths[names[entry["name"]]])
        bodies[entry["name"]] = body

    for scenario in doc["scenarios"]:
        root = a_c if scenario["verifier"] == "hub" else b_c
        verifier = h(scenario["verifier_id_hex"])
        for step in scenario["steps"]:
            if step["op"] != "proof":
                continue
            body = h(step["body_hex"])
            answer = step["expect"]
            good_tag = (len(body) == 120 and join_tag(join_key(root, project_id, gauge, verifier), label, body[:88]) == body[88:])
            if answer["answer"] in ("JOIN_ACCEPTED", "PEER_CONFIRMED"):
                test.assertTrue(good_tag, "{0}/{1}: accepted with a bad tag".format(scenario["name"], step["step"]))
                reply = h(answer["body_hex"])
                test.assertEqual(reply[4:88], body[4:88], "{0}/{1}: the answer echoes the proof".format(scenario["name"], step["step"]))
                test.assertEqual(reply[-32:], join_tag(join_key(root, project_id, verifier, gauge), label, reply[:-32]))
                if answer["answer"] == "JOIN_ACCEPTED":
                    test.assertEqual(reply[92:124], h(fixture["dictionary_sha256_hex"]))
                    test.assertEqual(reply[124:156], h(fixture["broadcast_key_hex"]))
            elif answer.get("detail") == "JOIN_PROOF_INVALID":
                test.assertFalse(good_tag, "{0}/{1}: refused, but its tag verifies".format(scenario["name"], step["step"]))

    check_answer_codes(test, doc, doc["scenarios"])

    prover = doc["prover"]
    test.assertEqual(h(prover["proof_sent"]), bodies["join_proof_to_a"])
    for case in prover["cases"]:
        body = h(case["body_hex"])
        from_bridge = case.get("from") == "bridge"
        key = keys["join_b_to_c"] if from_bridge else keys["join_a_to_c"]
        proof = bodies["join_proof_to_b"] if from_bridge else bodies["join_proof_to_a"]
        tag_ok = len(body) in (120, 188) and join_tag(key, label, body[:-32]) == body[-32:]
        echoes = body[4:88] == proof[4:88]
        if case["verdict"] in ("accept", "out_of_sync"):
            test.assertTrue(tag_ok and echoes, case["name"])
        if case["verdict"] == "accept" and not from_bridge:
            test.assertGreaterEqual(struct.unpack_from("<I", body, 88)[0], revision)
            test.assertEqual(body[92:124], h(prover["own_dictionary_sha256_hex"]))


# ---------------------------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------------------------

CORPORA = [
    ("provisioning_bootstrap_v1.json", check_class12),
    ("admin_envelope_v1.json", check_class10),
    ("management_envelope_v1.json", check_class11),
    ("join_proof_v1.json", check_class16),
]

# One value per corpus, changed in a copy: each check must notice.
INJECTED_EDITS = {
    "provisioning_bootstrap_v1.json": lambda doc: doc["srp"]["cases"][2].__setitem__("M1_hex", flip(doc["srp"]["cases"][2]["M1_hex"])),
    "admin_envelope_v1.json": lambda doc: doc["envelopes"][2].__setitem__("tag_hex", flip(doc["envelopes"][2]["tag_hex"])),
    "management_envelope_v1.json": lambda doc: doc["kdf"]["expected"].__setitem__("mgmt_d2c_hex", flip(doc["kdf"]["expected"]["mgmt_d2c_hex"])),
    "join_proof_v1.json": lambda doc: doc["bodies"][1].__setitem__("body_hex", flip(doc["bodies"][1]["body_hex"])),
}


def flip(hex_text):
    """Change the last hex digit."""
    return hex_text[:-1] + ("0" if hex_text[-1] != "0" else "1")


def answer_named(doc, step_name):
    for scenario in doc["scenarios"]:
        for step in scenario["steps"]:
            if step.get("step") == step_name:
                return step["expect"]
    raise KeyError(step_name)


# A second edit per envelope and join corpus, aimed at the answer-code checks (D-098).
CODE_EDITS = {
    "management_envelope_v1.json": lambda doc: answer_named(doc, "same_transaction_again").__setitem__("detail", "ALREADY_APPLIED"),
    "admin_envelope_v1.json": lambda doc: doc["roster_scenarios"][0]["steps"][2]["expect"]["body"].__setitem__("detail_code", 29),
    "join_proof_v1.json": lambda doc: [answer for scenario in doc["scenarios"] for step in scenario["steps"]
                                       for answer in [step.get("expect", {})] if "result" in answer][0]["result"].__setitem__("detail_code", 0),
}


class GeneratorsStillMakeTheCommittedFiles(unittest.TestCase):
    def test_bootstrap_generator(self):
        self.assertEqual(gen_bootstrap_v1.main(["--check"]), 0)

    def test_envelope_generator(self):
        self.assertEqual(gen_envelopes_v1.main(["--check"]), 0)

    def test_join_generator(self):
        self.assertEqual(gen_join_v1.main(["--check"]), 0)


class EveryByteIsRecomputedIndependently(unittest.TestCase):
    def test_class_12_provisioning_bootstrap(self):
        check_class12(self, load("provisioning_bootstrap_v1.json"))

    def test_class_10_admin_envelopes(self):
        check_class10(self, load("admin_envelope_v1.json"))

    def test_class_11_management_envelope(self):
        check_class11(self, load("management_envelope_v1.json"))

    def test_class_16_join_proof(self):
        check_class16(self, load("join_proof_v1.json"))


class TheChecksCanFail(unittest.TestCase):
    def test_each_check_fails_on_an_injected_edit(self):
        for name, check in CORPORA:
            with self.subTest(corpus=name):
                doc = copy.deepcopy(load(name))
                INJECTED_EDITS[name](doc)
                with self.assertRaises(AssertionError):
                    check(self, doc)

    def test_each_answer_code_check_fails_on_an_injected_edit(self):
        for name, check in CORPORA:
            if name not in CODE_EDITS:
                continue
            with self.subTest(corpus=name):
                doc = copy.deepcopy(load(name))
                CODE_EDITS[name](doc)
                with self.assertRaises(AssertionError):
                    check(self, doc)


class TheDetailRegistryIsOne(unittest.TestCase):
    """docs/17's numbered table, usb_authority_v1.json and the V1 vectors agree (D-090, D-097, D-098)."""

    def setUp(self):
        self.table = docs17_detail_registry()

    def test_the_table_is_numbered_from_0_without_gaps(self):
        self.assertEqual(sorted(self.table.values()), list(range(len(self.table))))
        self.assertGreaterEqual(len(self.table), 40)

    def test_d097s_names_are_codes_28_to_39_in_its_order(self):
        by_code = {code: name for name, code in self.table.items()}
        self.assertEqual([by_code[code] for code in range(28, 40)], D097_DETAILS)

    def test_usb_authority_agrees_with_the_table(self):
        for name, code in load("usb_authority_v1.json")["detail_codes"].items():
            self.assertEqual(self.table.get(name), code, name)

    def test_each_v1_corpus_agrees_with_the_table(self):
        for name in ("admin_envelope_v1.json", "management_envelope_v1.json", "join_proof_v1.json"):
            for detail, code in load(name)["constants"]["detail_codes"].items():
                self.assertEqual(self.table.get(detail), code, "{0}: {1}".format(name, detail))


if __name__ == "__main__":
    unittest.main()
