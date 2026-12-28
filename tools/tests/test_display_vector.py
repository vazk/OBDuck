"""schema/testvectors/display_bundle_v1.json, wire-format class 14 (D-094).

The endpoints that must pass this vector are the Gauge firmware's decoder and validator and the
Console's encoder and validator (docs/14-wire-format.md, the endpoint rule). This test is neither.
It checks that the committed file says what it claims: every hex re-encodes from its protoc text
or from the recipe its payload_note states; every length and digest recomputes; and every case,
decoded by a reader and judged by a validator written here from docs/14 section "Display bundle
format 1 - frozen", gets exactly the verdicts the file gives it at install and at boot. The
reader and the validator do not import the generator, so a hand edit, or a generator that drifts
from the decision, fails here before any endpoint runner sees it.

It also runs the generator's --check, so the committed file is what the generator writes.
"""

import hashlib
import json
import math
import os
import re
import struct
import subprocess
import sys
import unittest

import support

VECTOR = os.path.join(support.VECTORS, "display_bundle_v1.json")
AUTHORITY = os.path.join(support.VECTORS, "usb_authority_v1.json")
GENERATOR = os.path.join(support.TOOLS_DIR, "vectors", "gen_display_vectors.py")
PB_H = os.path.join(support.SCHEMA_DIR, "generated", "display.pb.h")
OPTIONS = os.path.join(support.SCHEMA_DIR, "display.options")


def load(path):
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)


def protoc_encode(text):
    completed = subprocess.run(
        ["protoc", "--proto_path=" + support.SCHEMA_DIR,
         "--encode=obduck.display.DisplayBundle", os.path.join(support.SCHEMA_DIR, "display.proto")],
        input=text.encode("utf-8"), capture_output=True, check=True)
    return completed.stdout


# ---------------------------------------------------------------------------------------------
# The format, as D-094 states it: field numbers, wire types and bounds. Written by hand from the
# decision, and checked against display.options below rather than read from it.
# ---------------------------------------------------------------------------------------------

VARINT, FIXED64, LENGTH, FIXED32 = 0, 1, 2, 5

PROFILES = {0: "DISPLAY_PROFILE_UNSPECIFIED", 1: "DISPLAY_PROFILE_WAVESHARE_143_SH8601",
            2: "DISPLAY_PROFILE_WAVESHARE_143_CO5300", 3: "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1",
            4: "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2"}
KINDS = {0: "WIDGET_KIND_UNSPECIFIED", 1: "WIDGET_KIND_DIAL", 2: "WIDGET_KIND_NUMBER",
         3: "WIDGET_KIND_BAR", 4: "WIDGET_KIND_LAMP"}
EXTENTS = {1: (466, 466), 2: (466, 466), 3: (280, 456), 4: (280, 456)}
COLORS = ("background_rgb", "foreground_rgb", "accent_rgb", "muted_rgb", "warning_rgb")

# message -> field number -> (name, kind, bound). kind is uint32, bool, float, string, bytes,
# enum:<table>, a message name, or "repeated:<message>". bound is a byte or count limit.
FIELDS = {
    "Colors": {index + 1: (name, "uint32", None) for index, name in enumerate(COLORS)},
    "Style": {1: ("kind", "enum:kind", None), 2: ("colors", "Colors", None)},
    "SignalBinding": {1: ("signal_name", "string", 39), 2: ("expected_unit", "string", 11)},
    "Scale": {1: ("minimum", "float", None), 2: ("maximum", "float", None),
              3: ("decimals", "uint32", None), 4: ("dirty_epsilon", "float", None)},
    "Bounds": {1: ("x", "uint32", None), 2: ("y", "uint32", None),
               3: ("width", "uint32", None), 4: ("height", "uint32", None)},
    "Widget": {1: ("kind", "enum:kind", None), 2: ("style_index", "uint32", None),
               3: ("label", "string", 15), 4: ("signal", "SignalBinding", None),
               5: ("scale", "Scale", None), 6: ("bounds", "Bounds", None)},
    "View": {1: ("name", "string", 23), 2: ("widgets", "repeated:Widget", 8)},
    "DisplayBundle": {1: ("format_version", "uint32", None),
                      2: ("target_device_id", "bytes", 16),
                      3: ("target_hardware", "string", 32),
                      4: ("display_profile", "enum:profile", None),
                      5: ("dictionary_sha256", "bytes", 32),
                      6: ("follow_group", "bool", None),
                      7: ("default_view_index", "uint32", None),
                      8: ("styles", "repeated:Style", 16),
                      9: ("views", "repeated:View", 8)},
}


class DecodeFailed(Exception):
    pass


def read_varint(data, position):
    value, shift = 0, 0
    while True:
        if position >= len(data):
            raise DecodeFailed("truncated varint")
        byte = data[position]
        position += 1
        value |= (byte & 0x7F) << shift
        if not byte & 0x80:
            return value, position
        shift += 7
        if shift >= 64:
            raise DecodeFailed("varint too long")


def wire_type_of(kind):
    if kind in ("uint32", "bool") or kind.startswith("enum:"):
        return VARINT
    if kind == "float":
        return FIXED32
    return LENGTH


def float_value(raw):
    value = struct.unpack("<f", raw)[0]
    if value != value:
        return "NaN"
    if math.isinf(value):
        return "Infinity" if value > 0 else "-Infinity"
    return value


def default(kind):
    if kind == "bool":
        return False
    if kind == "float":
        return 0.0
    if kind == "string":
        return ""
    if kind == "bytes":
        return b""
    if kind.startswith("repeated:"):
        return []
    if kind.startswith("enum:"):
        return KINDS[0] if kind == "enum:kind" else PROFILES[0]
    if kind in FIELDS:
        return None     # absent submessage
    return 0


def decode(message, data, bounded=True):
    """A model of the bytes, skipping unknown fields. Raises DecodeFailed as the firmware's
    bounded decoder must: truncation, a known field of the wrong wire type, a value too wide for
    a uint32, or a string, bytes or count over its bound."""
    fields = FIELDS[message]
    out = {name: default(kind) for name, kind, _ in fields.values()}
    position = 0
    while position < len(data):
        key, position = read_varint(data, position)
        number, wire = key >> 3, key & 7
        if number == 0:
            raise DecodeFailed("field number 0")
        if wire == VARINT:
            raw, position = read_varint(data, position)
        elif wire == FIXED64:
            raw, position = data[position:position + 8], position + 8
        elif wire == LENGTH:
            length, position = read_varint(data, position)
            raw, position = data[position:position + length], position + length
        elif wire == FIXED32:
            raw, position = data[position:position + 4], position + 4
        else:
            raise DecodeFailed("wire type {0}".format(wire))
        if position > len(data):
            raise DecodeFailed("truncated field {0}".format(number))
        if number not in fields:
            continue
        name, kind, bound = fields[number]
        if wire != wire_type_of(kind):
            raise DecodeFailed("{0}.{1} has wire type {2}".format(message, name, wire))
        if kind in ("uint32",) or kind.startswith("enum:"):
            if raw > 0xFFFFFFFF:
                raise DecodeFailed("{0}.{1} wider than 32 bits".format(message, name))
            if kind == "enum:kind":
                out[name] = KINDS.get(raw, raw)
            elif kind == "enum:profile":
                out[name] = PROFILES.get(raw, raw)
            else:
                out[name] = raw
        elif kind == "bool":
            out[name] = raw != 0
        elif kind == "float":
            out[name] = float_value(raw)
        elif kind == "string":
            if bounded and len(raw) > bound:
                raise DecodeFailed("{0}.{1} over {2} bytes".format(message, name, bound))
            out[name] = raw.decode("utf-8")
        elif kind == "bytes":
            if bounded and len(raw) > bound:
                raise DecodeFailed("{0}.{1} over {2} bytes".format(message, name, bound))
            out[name] = raw
        elif kind.startswith("repeated:"):
            if bounded and len(out[name]) >= bound:
                raise DecodeFailed("{0}.{1} over {2} entries".format(message, name, bound))
            out[name].append(decode(kind.split(":")[1], raw, bounded))
        else:
            out[name] = decode(kind, raw, bounded)
    return out


def as_model(decoded):
    """The decoded form in the vector's model notation: bytes as <name>_hex, absent submessages
    absent."""
    if isinstance(decoded, list):
        return [as_model(item) for item in decoded]
    if not isinstance(decoded, dict):
        return decoded
    out = {}
    for name, value in decoded.items():
        if value is None:
            continue
        if isinstance(value, bytes):
            out[name + "_hex"] = value.hex()
        else:
            out[name] = as_model(value)
    return out


def same_floats(left, right):
    """Equal models, where floats are equal only with equal bits (so -0.0 is not 0.0)."""
    if isinstance(left, dict) and isinstance(right, dict):
        return left.keys() == right.keys() and all(same_floats(left[k], right[k]) for k in left)
    if isinstance(left, list) and isinstance(right, list):
        return len(left) == len(right) and all(same_floats(a, b) for a, b in zip(left, right))
    if isinstance(left, float) and isinstance(right, float):
        return struct.pack("<f", left) == struct.pack("<f", right)
    if isinstance(left, bool) or isinstance(right, bool):
        return left is right
    return left == right


def holds_negative_zero(value):
    if isinstance(value, dict):
        return any(holds_negative_zero(item) for item in value.values())
    if isinstance(value, list):
        return any(holds_negative_zero(item) for item in value)
    return isinstance(value, float) and value == 0.0 and math.copysign(1.0, value) < 0


# ---------------------------------------------------------------------------------------------
# The validator: docs/14 § Display bundle format 1, "What makes a bundle invalid", in order.
# ---------------------------------------------------------------------------------------------

IDENT = re.compile(r"[a-z][a-z0-9_]*\Z")
UNIT = re.compile(r"[A-Za-z][A-Za-z0-9_]*\Z")


def printable(text, lowest, highest):
    raw = text.encode("utf-8")
    return lowest <= len(raw) <= highest and all(0x20 <= byte <= 0x7E for byte in raw)


def finite(value):
    return isinstance(value, float) and math.isfinite(value)


class Refused(Exception):
    def __init__(self, rule, **indices):
        Exception.__init__(self, rule)
        self.rule = rule
        self.indices = indices


def kind_number(value):
    if isinstance(value, int):
        return value
    return {name: number for number, name in KINDS.items()}[value]


def profile_number(value):
    if isinstance(value, int):
        return value
    return {name: number for number, name in PROFILES.items()}[value]


def parse_dictionary(text):
    signals = {}
    for line in text.splitlines()[1:]:
        match = re.match(r"slot\.(\d{3})\.(\w+)=(.*)\Z", line)
        if match:
            signals.setdefault(match.group(1), {})[match.group(2)] = match.group(3)
    return {entry["name"]: entry for entry in signals.values()}


def judge(data, stage, device, dictionary_sha256, signals):
    """The first rule `data` breaks at `stage` on `device`, or the boot outcome if none."""
    # 1. Decoding within the bounds.
    try:
        bundle = decode("DisplayBundle", data)
    except DecodeFailed:
        raise Refused("DECODE_FAILED")

    # 2. Format.
    if bundle["format_version"] != 1:
        raise Refused("FORMAT_UNSUPPORTED")

    # 3. Identity and target.
    device_id = bytes.fromhex(device["device_id_hex"])
    if (len(bundle["target_device_id"]) != 16 or not any(bundle["target_device_id"]) or
            len(bundle["dictionary_sha256"]) != 32):
        raise Refused("ID_INVALID")
    if bundle["target_device_id"] != device_id:
        raise Refused("DEVICE_MISMATCH")
    if bundle["target_hardware"] != device["hardware"]:
        raise Refused("HARDWARE_MISMATCH")
    profile = profile_number(bundle["display_profile"])
    if profile not in EXTENTS:
        raise Refused("PROFILE_UNKNOWN")
    if stage == "install" and profile != profile_number(device["panel"]):
        raise Refused("DISPLAY_PROFILE_MISMATCH")

    # 4. The dictionary it was compiled against, at install only.
    dictionary_current = bundle["dictionary_sha256"].hex() == dictionary_sha256
    if stage == "install" and not dictionary_current:
        raise Refused("DICTIONARY_MISMATCH")

    styles, views = bundle["styles"], bundle["views"]

    # 5. Required submessages.
    for s, style in enumerate(styles):
        if style["colors"] is None:
            raise Refused("FIELD_MISSING", style=s)
    for v, view in enumerate(views):
        for i, item in enumerate(view["widgets"]):
            if item["signal"] is None or item["scale"] is None or item["bounds"] is None:
                raise Refused("FIELD_MISSING", view=v, widget=i)

    # 6. Values out of range before they are narrowed into the model.
    for s, style in enumerate(styles):
        if kind_number(style["kind"]) not in (1, 2, 3, 4):
            raise Refused("STYLE_KIND_INVALID", style=s)
        if any(style["colors"][name] > 0xFFFFFF for name in COLORS):
            raise Refused("STYLE_COLOR_INVALID", style=s)
    if bundle["default_view_index"] > 0xFF:
        raise Refused("DEFAULT_VIEW_OUT_OF_RANGE")
    for v, view in enumerate(views):
        for i, item in enumerate(view["widgets"]):
            if kind_number(item["kind"]) not in (1, 2, 3, 4):
                raise Refused("WIDGET_KIND_INVALID", view=v, widget=i)
            if item["style_index"] > 0xFF:
                raise Refused("STYLE_REFERENCE_OUT_OF_RANGE", view=v, widget=i)
            if item["scale"]["decimals"] > 0xFF:
                raise Refused("DECIMALS_INVALID", view=v, widget=i)
            bounds = item["bounds"]
            if (bounds["x"] > 0x7FFF or bounds["y"] > 0x7FFF or bounds["width"] > 0xFFFF or
                    bounds["height"] > 0xFFFF):
                raise Refused("BOUNDS_INVALID", view=v, widget=i)

    # 7. validate_layout(), in its order (gauge_ui/layout.cpp), without its dictionary check.
    if not views:
        raise Refused("VIEW_REQUIRED")
    if bundle["default_view_index"] >= len(views):
        raise Refused("DEFAULT_VIEW_OUT_OF_RANGE")
    width_limit, height_limit = EXTENTS[profile]
    for v, view in enumerate(views):
        if view["name"] == "":
            raise Refused("VIEW_NAME_REQUIRED", view=v)
        for i, item in enumerate(view["widgets"]):
            reference = item["style_index"]
            if reference >= len(styles):
                raise Refused("STYLE_REFERENCE_OUT_OF_RANGE", view=v, widget=i, style=reference)
            if kind_number(styles[reference]["kind"]) != kind_number(item["kind"]):
                raise Refused("STYLE_KIND_MISMATCH", view=v, widget=i, style=reference)
            if item["signal"]["signal_name"] == "":
                raise Refused("SIGNAL_NAME_REQUIRED", view=v, widget=i)
            scale = item["scale"]
            if (not finite(scale["minimum"]) or not finite(scale["maximum"]) or
                    scale["minimum"] >= scale["maximum"]):
                raise Refused("SCALE_INVALID", view=v, widget=i)
            if scale["decimals"] > 6:
                raise Refused("DECIMALS_INVALID", view=v, widget=i)
            if not finite(scale["dirty_epsilon"]) or scale["dirty_epsilon"] < 0.0:
                raise Refused("DIRTY_EPSILON_INVALID", view=v, widget=i)
            bounds = item["bounds"]
            if bounds["width"] == 0 or bounds["height"] == 0:
                raise Refused("BOUNDS_INVALID", view=v, widget=i)
            if (bounds["x"] + bounds["width"] > width_limit or
                    bounds["y"] + bounds["height"] > height_limit):
                raise Refused("BOUNDS_OUTSIDE_PANEL", view=v, widget=i)

    # 8. Text grammars, rule by rule, each over the views and widgets in order.
    widgets = [(v, i, item) for v, view in enumerate(views) for i, item in enumerate(view["widgets"])]
    for v, i, item in widgets:
        if not IDENT.match(item["signal"]["signal_name"]):
            raise Refused("SIGNAL_NAME_INVALID", view=v, widget=i)
    for v, i, item in widgets:
        unit = item["signal"]["expected_unit"]
        if unit != "" and not UNIT.match(unit):
            raise Refused("EXPECTED_UNIT_INVALID", view=v, widget=i)
    for v, i, item in widgets:
        if not printable(item["label"], 0, 15):
            raise Refused("LABEL_INVALID", view=v, widget=i)
    for v, view in enumerate(views):
        if not printable(view["name"], 1, 23):
            raise Refused("VIEW_NAME_INVALID", view=v)
    if not printable(bundle["target_hardware"], 1, 32):
        raise Refused("HARDWARE_INVALID")

    # 9. Known signals of the wrong type or unit, at install only. At boot they degrade.
    unavailable = []
    for v, i, item in widgets:
        signal = signals.get(item["signal"]["signal_name"])
        if signal is None or signal["status"] != "active":
            unavailable.append([v, i])
            continue
        wanted = "bool" if kind_number(item["kind"]) == 4 else "f32"
        unit = item["signal"]["expected_unit"]
        if signal["type"] != wanted:
            if stage == "install":
                raise Refused("SIGNAL_TYPE_MISMATCH", view=v, widget=i)
            unavailable.append([v, i])
        elif unit != "" and unit != signal["unit"]:
            if stage == "install":
                raise Refused("EXPECTED_UNIT_MISMATCH", view=v, widget=i)
            unavailable.append([v, i])
    if stage == "install":
        return {"accepted": True}
    return {"accepted": True, "dictionary_current": dictionary_current,
            "unavailable_widgets": unavailable}


# docs/17 § Object transfer and layout install, the CommitObjectTransfer outcomes.
COMMIT = {"DECODE_FAILED": ("INVALID_ARGUMENT", "MALFORMED_PAYLOAD"),
          "FORMAT_UNSUPPORTED": ("UNSUPPORTED", "UNSUPPORTED_BUNDLE_FORMAT"),
          "DEVICE_MISMATCH": ("INVALID_ARGUMENT", "WRONG_TARGET"),
          "HARDWARE_MISMATCH": ("INVALID_ARGUMENT", "WRONG_TARGET"),
          "DISPLAY_PROFILE_MISMATCH": ("INVALID_ARGUMENT", "WRONG_TARGET"),
          "DICTIONARY_MISMATCH": ("WRONG_STATE", "DICTIONARY_MISMATCH")}


class DisplayBundleVectorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if shutil_which("protoc") is None:
            raise unittest.SkipTest("protoc is not on PATH")
        cls.vector = load(VECTOR)
        authority = load(AUTHORITY)
        cls.statuses = authority["status_codes"]
        cls.details = authority["detail_codes"]
        fixture = cls.vector["fixture"]
        cls.dictionary_sha256 = fixture["dictionary"]["sha256_hex"]
        cls.signals = parse_dictionary(fixture["dictionary"]["canonical_text"])
        cls.devices = fixture["devices"]

    def all_cases(self):
        for group in ("encode", "decode_only", "refused", "dictionary"):
            for entry in self.vector[group]:
                yield group, entry

    def expected_verdict(self, data, stage, device):
        try:
            return judge(data, stage, device, self.dictionary_sha256, self.signals)
        except Refused as refusal:
            verdict = {"accepted": False, "rule": refusal.rule, "indices": refusal.indices}
            if stage == "install":
                status, detail = COMMIT.get(refusal.rule,
                                            ("INVALID_ARGUMENT", "BUNDLE_CONTENT_INVALID"))
                verdict["commit"] = {"status": self.statuses[status], "status_name": status,
                                     "detail_code": self.details[detail], "detail_name": detail}
            return verdict

    # The file -------------------------------------------------------------------------------

    def test_the_generator_writes_the_committed_file(self):
        completed = subprocess.run([sys.executable, GENERATOR, "--check"],
                                   capture_output=True, text=True, check=False)
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def test_the_fixture_dictionary_is_its_own_and_hashes_as_stated(self):
        dictionary = self.vector["fixture"]["dictionary"]
        text = dictionary["canonical_text"].encode("ascii")
        self.assertEqual(hashlib.sha256(text).hexdigest(), dictionary["sha256_hex"])
        self.assertTrue(text.startswith(b"obduck/sigdict-canonical/v1\n"))
        self.assertNotEqual(self.vector["fixture"]["other_dictionary_sha256_hex"],
                            dictionary["sha256_hex"])
        self.assertEqual({name: (s["status"], s["type"], s["unit"])
                          for name, s in self.signals.items()},
                         {"engine_rpm": ("active", "f32", "rpm"),
                          "coolant_c": ("active", "f32", "degC"),
                          "mil_on": ("active", "bool", "bool"),
                          "old_boost": ("retired", "f32", "kPa")})
        project = support.read(os.path.join(support.SCHEMA_DIR, "generated",
                                            "sigdict_canonical_v1.txt"))
        self.assertNotEqual(project, dictionary["canonical_text"])

    def test_every_hex_reencodes_and_every_digest_recomputes(self):
        for group, entry in self.all_cases():
            label = group + "/" + entry["name"]
            data = bytes.fromhex(entry["hex"])
            self.assertEqual(len(data), entry["encoded_size"], label)
            self.assertEqual(hashlib.sha256(data).hexdigest(), entry["sha256_hex"], label)
            from_text = protoc_encode(entry["protoc_text"])
            if "payload_note" not in entry:
                self.assertEqual(from_text.hex(), entry["hex"], label)
            elif entry["name"] == "truncated":
                self.assertEqual(data, from_text[:-1], label)
            elif entry["name"] == "wrong_wire_type":
                self.assertEqual(from_text[:2], bytes.fromhex("0801"), label)
                self.assertEqual(data, bytes.fromhex("0a0101") + from_text[2:], label)
            else:
                # Built by hand around protoc's output: it must decode to the same model as
                # its protoc_text, and must not be those bytes.
                self.assertNotEqual(data, from_text, label)
                self.assertEqual(as_model(decode("DisplayBundle", data)),
                                 as_model(decode("DisplayBundle", from_text)), label)

    def test_every_model_is_what_its_bytes_decode_to(self):
        for group, entry in self.all_cases():
            if "model" not in entry:
                continue
            label = group + "/" + entry["name"]
            data = bytes.fromhex(entry["hex"])
            # Unbounded: an over-bound case still has a model, it just does not fit the Gauge.
            decoded = as_model(decode("DisplayBundle", data, bounded=False))
            self.assertTrue(same_floats(decoded, entry["model"]),
                            "{0}: decodes to\n{1}\nnot\n{2}".format(
                                label, json.dumps(decoded), json.dumps(entry["model"])))

    def test_no_encode_case_holds_negative_zero(self):
        for entry in self.vector["encode"]:
            self.assertFalse(holds_negative_zero(entry["model"]), entry["name"])
        names = [entry["name"] for entry in self.vector["decode_only"]
                 if holds_negative_zero(entry["model"])]
        self.assertEqual(names, ["negative_zero_minimum"])

    # The verdicts ---------------------------------------------------------------------------

    def test_every_case_gets_the_verdicts_the_file_gives_it(self):
        for group, entry in self.all_cases():
            device = self.devices[entry["device"]]
            data = bytes.fromhex(entry["hex"])
            for stage in ("install", "boot"):
                label = "{0}/{1} at {2}".format(group, entry["name"], stage)
                self.assertEqual(entry["verdicts"][stage],
                                 self.expected_verdict(data, stage, device), label)

    def test_the_groups_mean_what_they_say(self):
        for group in ("encode", "decode_only"):
            for entry in self.vector[group]:
                self.assertTrue(entry["verdicts"]["install"]["accepted"], entry["name"])
                self.assertTrue(entry["verdicts"]["boot"]["accepted"], entry["name"])
        for entry in self.vector["refused"] + self.vector["dictionary"][:2]:
            self.assertFalse(entry["verdicts"]["install"]["accepted"], entry["name"])
            self.assertIn("console_issue", entry, entry["name"])
        for entry in self.vector["dictionary"]:
            self.assertTrue(entry["verdicts"]["boot"]["accepted"], entry["name"])
            self.assertTrue(entry["verdicts"]["boot"]["unavailable_widgets"], entry["name"])

    def test_every_rule_of_the_ordered_list_is_reached(self):
        reached = {entry["verdicts"][stage]["rule"]
                   for _, entry in self.all_cases() for stage in ("install", "boot")
                   if not entry["verdicts"][stage]["accepted"]}
        expected = {"DECODE_FAILED", "FORMAT_UNSUPPORTED", "ID_INVALID", "DEVICE_MISMATCH",
                    "HARDWARE_MISMATCH", "PROFILE_UNKNOWN", "DISPLAY_PROFILE_MISMATCH",
                    "DICTIONARY_MISMATCH", "FIELD_MISSING", "WIDGET_KIND_INVALID",
                    "STYLE_KIND_INVALID", "STYLE_COLOR_INVALID", "STYLE_REFERENCE_OUT_OF_RANGE",
                    "DECIMALS_INVALID", "BOUNDS_INVALID", "VIEW_REQUIRED",
                    "DEFAULT_VIEW_OUT_OF_RANGE", "VIEW_NAME_REQUIRED", "STYLE_KIND_MISMATCH",
                    "SIGNAL_NAME_REQUIRED", "SCALE_INVALID", "DIRTY_EPSILON_INVALID",
                    "BOUNDS_OUTSIDE_PANEL", "SIGNAL_NAME_INVALID", "EXPECTED_UNIT_INVALID",
                    "LABEL_INVALID", "VIEW_NAME_INVALID", "SIGNAL_TYPE_MISMATCH",
                    "EXPECTED_UNIT_MISMATCH"}
        self.assertEqual(reached, expected)

    # The bounds -----------------------------------------------------------------------------

    def test_the_decisions_bounds_are_display_options(self):
        stated = {}
        for line in support.read(OPTIONS).splitlines():
            match = re.match(r"^obduck\.display\.(\w+)\.(\w+)\s+max_(size|count):(\d+)", line)
            if match:
                stated[(match.group(1), match.group(2))] = (match.group(3), int(match.group(4)))
        table = {}
        for message, fields in FIELDS.items():
            for name, kind, bound in fields.values():
                if bound is None:
                    continue
                if kind == "string":
                    table[(message, name)] = ("size", bound + 1)
                elif kind == "bytes":
                    table[(message, name)] = ("size", bound)
                else:
                    table[(message, name)] = ("count", bound)
        # display.options also bounds format 2 (D-100), whose messages have their own names.
        # Format 1's lines must be exactly its table; every other line must be format 2's.
        format_2 = {"Channel", "WidgetV2", "ViewV2", "DisplayBundleV2"}
        self.assertEqual({key: value for key, value in stated.items() if key[0] not in format_2}, table)
        self.assertTrue(all(key[0] in format_2 for key in stated if key not in table))

    def test_maximal_is_within_the_largest_encoding(self):
        size = int(re.search(r"#define obduck_display_DisplayBundle_size\s+(\d+)",
                             support.read(PB_H)).group(1))
        self.assertEqual(size, self.vector["fixture"]["max_encoded_bytes"])
        maximal = [entry for entry in self.vector["encode"] if entry["name"] == "maximal"][0]
        self.assertEqual(maximal["max_encoded_bytes"], size)
        self.assertLessEqual(maximal["encoded_size"], size)
        model = maximal["model"]
        self.assertEqual(len(model["styles"]), 16)
        self.assertEqual([len(view["widgets"]) for view in model["views"]], [8] * 8)
        for view in model["views"]:
            self.assertEqual(len(view["name"]), 23)
            for item in view["widgets"]:
                self.assertEqual(len(item["signal"]["signal_name"]), 39)
                self.assertEqual(len(item["signal"]["expected_unit"]), 11)
                self.assertEqual(len(item["label"]), 15)

    def test_the_commit_answers_use_the_shared_registry(self):
        for _, entry in self.all_cases():
            commit = entry["verdicts"]["install"].get("commit")
            if commit is None:
                continue
            self.assertEqual(self.statuses[commit["status_name"]], commit["status"])
            self.assertEqual(self.details[commit["detail_name"]], commit["detail_code"])


def shutil_which(name):
    import shutil
    return shutil.which(name)


if __name__ == "__main__":
    unittest.main()
