"""schema/testvectors/radio_ctl_fragment_v1.json, wire-format class 13 (D-074, D-077, D-078, D-079).

The firmware is the endpoint that must pass this vector (docs/14-wire-format.md: radio classes
are firmware formats). This test is not that endpoint. It reads the committed bytes with a
decoder written here from the tables in docs/14 § CTL plane, so a hand edit that leaves a case's
bytes and its stated fields disagreeing fails before any firmware runner sees it.
"""

import json
import os
import struct
import unittest

import support

VECTOR = os.path.join(support.VECTORS, "radio_ctl_fragment_v1.json")

OPEN, DATA, ACK, NACK, CLOSE, CRITICAL = 0x01, 0x02, 0x04, 0x08, 0x10, 0x20
RESERVED = 0xC0
HEADER_BYTES = 11
MAX_PLAINTEXT = 222
PAYLOAD = 211
VALID = {
    OPEN | DATA: "OPEN_DATA",
    OPEN | DATA | CRITICAL: "OPEN_DATA",
    DATA: "DATA",
    DATA | CLOSE: "DATA_CLOSE",
    ACK: "ACK",
    NACK: "NACK",
    CLOSE: "CLOSE",
}


class Malformed(Exception):
    pass


def decode(raw):
    """docs/14 § CTL plane, with the rules D-077, D-078 and D-079 settled."""
    if len(raw) < HEADER_BYTES or len(raw) > MAX_PLAINTEXT:
        raise Malformed("length")
    stream_id, index, total, flags = struct.unpack_from("<HIIB", raw, 0)
    payload = raw[HEADER_BYTES:]
    if stream_id == 0:
        raise Malformed("stream_id")
    kind = VALID.get(flags & ~RESERVED & 0xFF)
    if kind is None:
        raise Malformed("flags")
    out = {"stream_id": stream_id, "frag_index": index, "frag_total": total, "flags": flags,
           "kind": kind}
    if flags & DATA:
        if total == 0 or index >= total:
            raise Malformed("index")
        if flags & OPEN and index != 0:
            raise Malformed("open")
        out["critical"] = bool(flags & CRITICAL)
        data = payload
        if flags & CLOSE:
            if index != total - 1 or len(payload) < 4:
                raise Malformed("close")
            out["close"] = struct.unpack_from("<HH", payload, 0)
            if out["close"][0] != 0:
                # D-079: DATA|CLOSE carries COMPLETE; a failure is a bare CLOSE.
                raise Malformed("data close code")
            data = payload[4:]
        if index < total - 1 and len(data) != PAYLOAD:
            # D-078: the one short fragment stands at frag_total - 2 and carries 208 to 210
            # bytes, more than fit after a close record. Its empty DATA|CLOSE is the stream's
            # check.
            if not (index == total - 2 and PAYLOAD - 4 < len(data) < PAYLOAD):
                raise Malformed("size")
        out["data_hex"] = data.hex()
        return out
    if index != 0 or total != 0:
        raise Malformed("record fragment fields")
    if kind == "ACK":
        if len(payload) < 8:
            raise Malformed("ack")
        out["ack"] = dict(zip(("contiguous", "selective"), struct.unpack_from("<II", payload, 0)))
    elif kind == "NACK":
        if len(payload) < 1 or payload[0] == 0 or payload[0] > 16 or len(payload) < 1 + 4 * payload[0]:
            raise Malformed("nack")
        out["nack"] = list(struct.unpack_from("<" + "I" * payload[0], payload, 1))
    else:
        if len(payload) < 4:
            raise Malformed("close record")
        out["close"] = struct.unpack_from("<HH", payload, 0)
    return out


class CtlFragmentVectorTests(unittest.TestCase):
    def setUp(self):
        with open(VECTOR, "r", encoding="utf-8") as handle:
            self.document = json.load(handle)

    def test_the_vector_is_class_13_and_hand_authored_from_docs_14(self):
        self.assertEqual(self.document["wire_format_class"], 13)
        self.assertIn("docs/14-wire-format.md", self.document["reference"])
        self.assertNotIn("generated_by", self.document)

    def test_the_close_code_registry_is_d_074s_with_d_077s_additions(self):
        names = [entry["name"] for entry in self.document["close_codes"]]
        self.assertEqual(names, ["COMPLETE", "TIMEOUT", "RETRY_EXHAUSTED", "CANCELLED", "MALFORMED",
                                 "UNSUPPORTED", "UNSUPPORTED_CRITICAL", "TOO_LARGE",
                                 "INTEGRITY_FAILED", "BUSY", "PEER_RESTARTED", "INTERNAL_ERROR",
                                 "UNKNOWN_STREAM", "RATE_LIMITED"])
        self.assertEqual([entry["code"] for entry in self.document["close_codes"]], list(range(14)))

    def test_every_valid_frame_decodes_to_its_stated_fields(self):
        for case in self.document["frames"]:
            with self.subTest(case=case["name"]):
                decoded = decode(bytes.fromhex(case["hex"]))
                expected = case["expected"]
                for key in ("stream_id", "frag_index", "frag_total", "flags", "kind"):
                    self.assertEqual(decoded[key], expected[key], key)
                if "data_hex" in expected:
                    self.assertEqual(decoded["data_hex"], expected["data_hex"])
                    self.assertEqual(decoded["critical"], expected["critical"])
                if "close" in expected:
                    self.assertEqual(decoded["close"],
                                     (expected["close"]["code"], expected["close"]["detail"]))
                if "ack" in expected:
                    self.assertEqual(decoded["ack"], expected["ack"])
                if "nack" in expected:
                    self.assertEqual(decoded["nack"], expected["nack"])

    def test_every_refusal_is_malformed_and_says_why(self):
        for case in self.document["refusals"]:
            with self.subTest(case=case["name"]):
                self.assertEqual(case["expected"], "MALFORMED")
                self.assertTrue(case["reason"].strip())
                with self.assertRaises(Malformed):
                    decode(bytes.fromhex(case["hex"]))

    def test_every_valid_flag_combination_and_every_close_code_appears(self):
        seen_flags = {case["expected"]["flags"] & ~RESERVED & 0xFF for case in self.document["frames"]}
        self.assertEqual(seen_flags, set(VALID))
        seen_codes = {case["expected"]["close"]["code"] for case in self.document["frames"]
                      if "close" in case["expected"]}
        self.assertTrue(set(range(14)) <= seen_codes)

    def test_no_case_is_provisional_once_d_077_settled_the_open_points(self):
        provisional = [case["name"] for case in self.document["frames"] + self.document["refusals"]
                       if "provisional" in case]
        self.assertEqual(provisional, [])
        self.assertNotIn("provisional_note", self.document)


if __name__ == "__main__":
    unittest.main()
