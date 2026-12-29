"""schema/testvectors/display_bundle_v2.json, wire-format class 17 (D-100).

The endpoints that must pass this vector are the Gauge firmware's decoder and validator and the
Console's encoder and validator, once GV2 and GV4 build them (docs/14-wire-format.md, the
endpoint rule). This test is neither. It checks that the committed file says what it claims:
every hex re-encodes from its protoc text or from the recipe its payload_note states; every
length and digest recomputes; and every case, decoded by a reader and judged by a validator
written here from docs/14 section "Display bundle format 2 - candidate", gets exactly the
verdicts the file gives it at install and at boot. The reader parses the protobuf wire format by
hand, and neither it nor the validator imports the generator, its fixture, protoc's decoder or
generated code, so a hand edit, or a generator that drifts from the section, fails here.

It also checks that every rule of the section's ordered list is reached, that display.options'
format 2 lines are the section's bounds, that the maximal case fits
obduck_display_DisplayBundleV2_size, and that the committed file is what the generator writes.
"""

import decimal
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import unittest

import support

VECTOR = os.path.join(support.VECTORS, "display_bundle_v2.json")
AUTHORITY = os.path.join(support.VECTORS, "usb_authority_v1.json")
GENERATOR = os.path.join(support.TOOLS_DIR, "vectors", "gen_display_v2_vectors.py")
PB_H = os.path.join(support.SCHEMA_DIR, "generated", "display.pb.h")
OPTIONS = os.path.join(support.SCHEMA_DIR, "display.options")
PROTO = os.path.join(support.SCHEMA_DIR, "display.proto")
DOC = os.path.join(support.REPO_ROOT, "docs", "14-wire-format.md")
V2_MESSAGE = "obduck.display.DisplayBundleV2"


def load(path):
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)


def protoc_encode(text, message):
    completed = subprocess.run(
        ["protoc", "--proto_path=" + support.SCHEMA_DIR, "--encode=" + message, PROTO],
        input=text.encode("utf-8"), capture_output=True, check=True)
    return completed.stdout


def format_2_section():
    text = support.read(DOC)
    start = text.index("### Display bundle format 2")
    end = text.index("\n## ", start)
    return text[start:end]


# ---------------------------------------------------------------------------------------------
# The format, as docs/14 states it: field numbers, wire types and bounds. Written by hand from
# the section, and checked against display.options and the section's own sentences below.
# ---------------------------------------------------------------------------------------------

LABEL_BYTES = 15
SIGNAL_NAME_BYTES = 39
SOURCE_UNIT_BYTES = 11
VIEW_NAME_BYTES = 23
HARDWARE_BYTES = 32
WIDGETS_PER_VIEW = 8
CHANNELS_PER_VIEW = 16
POINTS_PER_VIEW = 102
POINTS_PER_WIDGET = 51
STYLES = 16
VIEWS = 8

VARINT, FIXED64, LENGTH, FIXED32 = 0, 1, 2, 5

PROFILES = {0: "DISPLAY_PROFILE_UNSPECIFIED", 1: "DISPLAY_PROFILE_WAVESHARE_143_SH8601",
            2: "DISPLAY_PROFILE_WAVESHARE_143_CO5300", 3: "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1",
            4: "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2"}
KINDS = {0: "WIDGET_KIND_UNSPECIFIED", 1: "WIDGET_KIND_DIAL", 2: "WIDGET_KIND_NUMBER",
         3: "WIDGET_KIND_BAR", 4: "WIDGET_KIND_LAMP", 5: "WIDGET_KIND_DUAL",
         6: "WIDGET_KIND_COLUMNS", 7: "WIDGET_KIND_GFORCE", 8: "WIDGET_KIND_STRIP",
         9: "WIDGET_KIND_XY"}
STYLE_NAMES = {0: "GAUGE_STYLE_UNSPECIFIED", 1: "GAUGE_STYLE_ROUNDED_RING",
               2: "GAUGE_STYLE_NEEDLE_DIAL", 3: "GAUGE_STYLE_GLOW_ARC", 4: "GAUGE_STYLE_FLAT_BLOCK",
               5: "GAUGE_STYLE_LED_SEGMENTS", 6: "GAUGE_STYLE_TICK_SCALE",
               7: "GAUGE_STYLE_FINE_LINE"}
FONT_NAMES = {0: "VALUE_FONT_UNSPECIFIED", 1: "VALUE_FONT_NUNITO_800", 2: "VALUE_FONT_OUTFIT_500",
              3: "VALUE_FONT_INTER_600", 4: "VALUE_FONT_MANROPE_700",
              5: "VALUE_FONT_BARLOW_CONDENSED_600", 6: "VALUE_FONT_OSWALD_500",
              7: "VALUE_FONT_JOST_500", 8: "VALUE_FONT_RUSSO_ONE_400",
              9: "VALUE_FONT_ORBITRON_600", 10: "VALUE_FONT_AUDIOWIDE_400",
              11: "VALUE_FONT_BEBAS_NEUE_400", 12: "VALUE_FONT_SPACE_GROTESK_600",
              13: "VALUE_FONT_TEKO_600", 14: "VALUE_FONT_SAIRA_CONDENSED_700",
              15: "VALUE_FONT_SHARE_TECH_MONO_400", 16: "VALUE_FONT_SAIRA_CONDENSED_600",
              17: "VALUE_FONT_CHAKRA_PETCH_600", 18: "VALUE_FONT_INTER_300",
              19: "VALUE_FONT_JETBRAINS_MONO_500"}
UNIT_NAMES = {0: "DISPLAY_UNIT_UNSPECIFIED", 1: "DISPLAY_UNIT_BAR", 2: "DISPLAY_UNIT_PSI",
              3: "DISPLAY_UNIT_KPA", 4: "DISPLAY_UNIT_DEGC", 5: "DISPLAY_UNIT_DEGF",
              6: "DISPLAY_UNIT_KPH", 7: "DISPLAY_UNIT_MPH", 8: "DISPLAY_UNIT_RPM",
              9: "DISPLAY_UNIT_PCT", 10: "DISPLAY_UNIT_V", 11: "DISPLAY_UNIT_AFR",
              12: "DISPLAY_UNIT_LAMBDA", 13: "DISPLAY_UNIT_G", 14: "DISPLAY_UNIT_COUNT"}
ENUMS = {"profile": PROFILES, "kind": KINDS, "style": STYLE_NAMES, "font": FONT_NAMES,
         "unit": UNIT_NAMES}
WIDGET_FLAGS = 1 | 2 | 4 | 8
COLORS = ("background_rgb", "foreground_rgb", "accent_rgb", "muted_rgb", "warning_rgb",
          "track_rgb", "accent2_rgb")

DIAL, NUMBER, BAR, LAMP, DUAL, COLUMNS, GFORCE, STRIP, XY = range(1, 10)

# The geometry of the profiles format 2 takes: 1 and 2 as in format 1, and 5, whose geometry
# matches the 1.43 inch board's (D-100).
EXTENTS = {1: (466, 466), 2: (466, 466), 5: (466, 466)}

# message -> field number -> (name, kind, bound). kind is uint32, bool, float, optfloat (proto3
# `optional`, absent unless on the wire), string, bytes, enum:<table>, a message name, or
# "repeated:<message>". Reserved numbers (StyleV2 1, WidgetV2 3 to 5) are not listed, so they
# are skipped as unknown.
FIELDS = {
    "ColorsV2": {index + 1: (name, "uint32", None) for index, name in enumerate(COLORS)},
    "StyleV2": {2: ("colors", "ColorsV2", None), 3: ("style", "enum:style", None),
                4: ("value_font", "enum:font", None), 5: ("light_face", "bool", None)},
    "Channel": {1: ("label", "string", LABEL_BYTES),
                2: ("signal_name", "string", SIGNAL_NAME_BYTES),
                3: ("source_unit", "string", SOURCE_UNIT_BYTES),
                4: ("unit", "enum:unit", None), 5: ("gain", "float", None),
                6: ("offset", "float", None), 7: ("minimum", "float", None),
                8: ("maximum", "float", None), 9: ("decimals", "uint32", None),
                10: ("dirty_epsilon", "float", None), 11: ("warn_lo", "optfloat", None),
                12: ("warn_hi", "optfloat", None), 13: ("target", "optfloat", None),
                14: ("origin", "optfloat", None)},
    "Point": {1: ("x", "float", None), 2: ("y", "float", None)},
    "Bounds": {1: ("x", "uint32", None), 2: ("y", "uint32", None),
               3: ("width", "uint32", None), 4: ("height", "uint32", None)},
    "WidgetV2": {1: ("kind", "enum:kind", None), 2: ("style_index", "uint32", None),
                 6: ("bounds", "Bounds", None), 7: ("channel_count", "uint32", None),
                 8: ("variant", "uint32", None), 9: ("flags", "uint32", None),
                 10: ("param", "uint32", None), 11: ("reference_point_count", "uint32", None)},
    "ViewV2": {1: ("name", "string", VIEW_NAME_BYTES),
               2: ("widgets", "repeated:WidgetV2", WIDGETS_PER_VIEW),
               3: ("channels", "repeated:Channel", CHANNELS_PER_VIEW),
               4: ("reference_points", "repeated:Point", POINTS_PER_VIEW)},
    "DisplayBundleV2": {1: ("format_version", "uint32", None),
                        2: ("target_device_id", "bytes", 16),
                        3: ("target_hardware", "string", HARDWARE_BYTES),
                        4: ("display_profile", "enum:profile", None),
                        5: ("dictionary_sha256", "bytes", 32),
                        6: ("follow_group", "bool", None),
                        7: ("default_view_index", "uint32", None),
                        8: ("styles", "repeated:StyleV2", STYLES),
                        9: ("views", "repeated:ViewV2", VIEWS),
                        10: ("brightness_percent", "uint32", None)},
}

# Format 1's message as D-094 froze it, which display.proto no longer has (D-105). Only the
# format_1_bundle case is read with it: the bytes a Gauge flashed over format 1 may still hold.
FORMAT_1_FIELDS = {
    "Colors": {index + 1: (name, "uint32", None) for index, name in enumerate(COLORS[:5])},
    "Style": {1: ("kind", "enum:kind", None), 2: ("colors", "Colors", None)},
    "SignalBinding": {1: ("signal_name", "string", SIGNAL_NAME_BYTES),
                      2: ("expected_unit", "string", SOURCE_UNIT_BYTES)},
    "Scale": {1: ("minimum", "float", None), 2: ("maximum", "float", None),
              3: ("decimals", "uint32", None), 4: ("dirty_epsilon", "float", None)},
    "Bounds": FIELDS["Bounds"],
    "Widget": {1: ("kind", "enum:kind", None), 2: ("style_index", "uint32", None),
               3: ("label", "string", LABEL_BYTES), 4: ("signal", "SignalBinding", None),
               5: ("scale", "Scale", None), 6: ("bounds", "Bounds", None)},
    "View": {1: ("name", "string", VIEW_NAME_BYTES),
             2: ("widgets", "repeated:Widget", WIDGETS_PER_VIEW)},
    "DisplayBundle": {**{number: FIELDS["DisplayBundleV2"][number] for number in range(1, 8)},
                      8: ("styles", "repeated:Style", STYLES),
                      9: ("views", "repeated:View", VIEWS)},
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
    if kind in ("float", "optfloat"):
        return FIXED32
    return LENGTH


def float_value(raw):
    value = struct.unpack("<f", raw)[0]
    if value != value:
        return "NaN"
    if math.isinf(value):
        return "Infinity" if value > 0 else "-Infinity"
    return value


def default(kind, table=FIELDS):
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
        return ENUMS[kind.split(":")[1]][0]
    if kind == "optfloat" or kind in table:
        return None     # absent
    return 0


def decode(message, data, bounded=True, table=FIELDS):
    """A model of the bytes, skipping unknown fields. Raises DecodeFailed as the firmware's
    bounded decoder must: truncation, a known field of the wrong wire type, a value too wide for
    a uint32, or a string, bytes or count over its bound."""
    fields = table[message]
    out = {name: default(kind, table) for name, kind, _ in fields.values()}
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
        if kind == "uint32" or kind.startswith("enum:"):
            if raw > 0xFFFFFFFF:
                raise DecodeFailed("{0}.{1} wider than 32 bits".format(message, name))
            if kind.startswith("enum:"):
                out[name] = ENUMS[kind.split(":")[1]].get(raw, raw)
            else:
                out[name] = raw
        elif kind == "bool":
            out[name] = raw != 0
        elif kind in ("float", "optfloat"):
            out[name] = float_value(raw)
        elif kind in ("string", "bytes"):
            if bounded and len(raw) > bound:
                raise DecodeFailed("{0}.{1} over {2} bytes".format(message, name, bound))
            out[name] = raw.decode("utf-8") if kind == "string" else raw
        elif kind.startswith("repeated:"):
            if bounded and len(out[name]) >= bound:
                raise DecodeFailed("{0}.{1} over {2} entries".format(message, name, bound))
            out[name].append(decode(kind.split(":")[1], raw, bounded, table))
        else:
            out[name] = decode(kind, raw, bounded, table)
    return out


def as_model(decoded):
    """The decoded form in the vector's model notation: bytes as <name>_hex, absent submessages
    and absent optional floats absent."""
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
# The validator: docs/14 § Display bundle format 2, "What makes a format 2 bundle invalid", in
# order. Each step runs over the styles, then the views in order, each view's widgets in order
# and each widget's channels in order; within one element, a step's rules run in list order.
# ---------------------------------------------------------------------------------------------

IDENT = re.compile(r"[a-z][a-z0-9_]*\Z")
UNIT = re.compile(r"[A-Za-z][A-Za-z0-9_]*\Z")
CHANNEL_COUNTS = {DIAL: (1,), NUMBER: (1,), BAR: (1,), STRIP: (1,), LAMP: (1,), DUAL: (2,),
                  GFORCE: (2,), XY: (2,), COLUMNS: tuple(range(2, 9))}
SIGNAL_TYPE = {kind: ("bool" if kind == LAMP else "f32") for kind in CHANNEL_COUNTS}
VARIANTS = {DIAL: (0, 1), BAR: (0, 1)}
PARAMS = {STRIP: range(10, 301), GFORCE: range(4, 17)}
NUMERIC = ("gain", "offset", "minimum", "maximum", "dirty_epsilon")
OPTIONAL = ("warn_lo", "warn_hi", "target", "origin")


def printable(text, lowest, highest):
    raw = text.encode("utf-8")
    return lowest <= len(raw) <= highest and all(0x20 <= byte <= 0x7E for byte in raw)


def finite(value):
    return isinstance(value, float) and math.isfinite(value)


def number(value, table):
    if isinstance(value, int):
        return value
    return {name: index for index, name in table.items()}[value]


def is_set(value):
    """An implicit-presence float is set when its bits are not +0.0's."""
    return isinstance(value, str) or struct.pack("<f", value) != b"\0\0\0\0"


def width(value, decimals):
    """docs/14: written with exactly `decimals` digits after the point, rounded half away from
    zero, with a leading - for a negative value."""
    quantum = decimal.Decimal(1).scaleb(-decimals)
    rounded = decimal.Decimal(abs(value)).quantize(quantum, rounding=decimal.ROUND_HALF_UP)
    return len("{0:f}".format(rounded)) + (1 if value < 0 else 0)


class Refused(Exception):
    def __init__(self, rule, step, **indices):
        Exception.__init__(self, rule)
        self.rule = rule
        self.step = step
        self.indices = indices


def parse_dictionary(text):
    signals = {}
    for line in text.splitlines()[1:]:
        match = re.match(r"slot\.(\d{3})\.(\w+)=(.*)\Z", line)
        if match:
            signals.setdefault(match.group(1), {})[match.group(2)] = match.group(3)
    return {entry["name"]: entry for entry in signals.values()}


def spans(widgets, field, length):
    """Each widget's [start, end) in its view's list, by the running sum of `field`, clipped to
    the list. Exact once step 7 has checked that the counts add up."""
    out, start = [], 0
    for item in widgets:
        end = start + item[field]
        out.append((min(start, length), min(end, length)))
        start = end
    return out


def channels_of(view):
    """(widget index, channel index, kind, channel) in order, attributing by channel_count."""
    for i, (start, end) in enumerate(spans(view["widgets"], "channel_count", len(view["channels"]))):
        kind = number(view["widgets"][i]["kind"], KINDS)
        for c in range(start, end):
            yield i, c - start, kind, view["channels"][c]


def judge(data, stage, device, dictionary_sha256, signals, image):
    """The first rule `data` breaks at `stage` on `device`, or the boot outcome if none."""
    # 1. Decoding within display.options.
    try:
        bundle = decode("DisplayBundleV2", data)
    except DecodeFailed:
        raise Refused("DECODE_FAILED", 1)

    # 2. Format.
    if bundle["format_version"] != 2:
        raise Refused("FORMAT_UNSUPPORTED", 2)

    # 3. Identity, as in format 1, with format 2's profiles.
    device_id = bytes.fromhex(device["device_id_hex"])
    if (len(bundle["target_device_id"]) != 16 or not any(bundle["target_device_id"]) or
            len(bundle["dictionary_sha256"]) != 32):
        raise Refused("ID_INVALID", 3)
    if bundle["target_device_id"] != device_id:
        raise Refused("DEVICE_MISMATCH", 3)
    if bundle["target_hardware"] != device["hardware"]:
        raise Refused("HARDWARE_MISMATCH", 3)
    profile = number(bundle["display_profile"], PROFILES)
    if profile not in EXTENTS:
        raise Refused("PROFILE_UNKNOWN", 3)
    if stage == "install" and profile != number(device["panel"], PROFILES):
        raise Refused("DISPLAY_PROFILE_MISMATCH", 3)

    # 4. Another dictionary, at install only.
    dictionary_current = bundle["dictionary_sha256"].hex() == dictionary_sha256
    if stage == "install" and not dictionary_current:
        raise Refused("DICTIONARY_MISMATCH", 4)

    styles, views = bundle["styles"], bundle["views"]

    # 5. Required submessages.
    for s, style in enumerate(styles):
        if style["colors"] is None:
            raise Refused("FIELD_MISSING", 5, style=s)
    for v, view in enumerate(views):
        for i, item in enumerate(view["widgets"]):
            if item["bounds"] is None:
                raise Refused("FIELD_MISSING", 5, view=v, widget=i)

    # 6. Values out of range before narrowing. A channel is named by the widget its position
    # falls in by the running channel_count, which step 7 has not yet checked.
    supported_styles = {number(name, STYLE_NAMES) for name in image["gauge_styles"]}
    supported_fonts = {number(name, FONT_NAMES) for name in image["value_fonts"]}
    supported_units = {number(name, UNIT_NAMES) for name in image["display_units"]}
    for s, style in enumerate(styles):
        if number(style["style"], STYLE_NAMES) not in supported_styles - {0}:
            raise Refused("STYLE_UNSUPPORTED", 6, style=s)
        if number(style["value_font"], FONT_NAMES) not in supported_fonts - {0}:
            raise Refused("VALUE_FONT_UNSUPPORTED", 6, style=s)
        if any(style["colors"][name] > 0xFFFFFF for name in COLORS):
            raise Refused("STYLE_COLOR_INVALID", 6, style=s)
    if 1 <= bundle["brightness_percent"] <= 19 or bundle["brightness_percent"] > 100:
        raise Refused("BRIGHTNESS_INVALID", 6)
    if bundle["default_view_index"] > 0xFF:
        raise Refused("DEFAULT_VIEW_OUT_OF_RANGE", 6)
    for v, view in enumerate(views):
        by_widget = {}
        for i, c, _, entry in channels_of(view):
            by_widget.setdefault(i, []).append((c, entry))
        for i, item in enumerate(view["widgets"]):
            if number(item["kind"], KINDS) not in CHANNEL_COUNTS:
                raise Refused("WIDGET_KIND_INVALID", 6, view=v, widget=i)
            if item["flags"] & ~WIDGET_FLAGS:
                raise Refused("FLAGS_INVALID", 6, view=v, widget=i)
            if item["style_index"] > 0xFF:
                raise Refused("STYLE_REFERENCE_OUT_OF_RANGE", 6, view=v, widget=i)
            bounds = item["bounds"]
            if (bounds["x"] > 0x7FFF or bounds["y"] > 0x7FFF or bounds["width"] > 0xFFFF or
                    bounds["height"] > 0xFFFF):
                raise Refused("BOUNDS_INVALID", 6, view=v, widget=i)
            for c, entry in by_widget.get(i, []):
                if number(entry["unit"], UNIT_NAMES) not in supported_units:
                    raise Refused("DISPLAY_UNIT_INVALID", 6, view=v, widget=i, channel=c)
                if entry["decimals"] > 0xFF:
                    raise Refused("DECIMALS_INVALID", 6, view=v, widget=i, channel=c)

    # 7. The structure. A view's sums are checked after its widgets' own counts: a sum means
    # something only once each count is one its kind takes.
    if not views:
        raise Refused("VIEW_REQUIRED", 7)
    if bundle["default_view_index"] >= len(views):
        raise Refused("DEFAULT_VIEW_OUT_OF_RANGE", 7)
    panel_width, panel_height = EXTENTS[profile]
    for v, view in enumerate(views):
        if view["name"] == "":
            raise Refused("VIEW_NAME_REQUIRED", 7, view=v)
        for i, item in enumerate(view["widgets"]):
            kind = number(item["kind"], KINDS)
            if item["style_index"] >= len(styles):
                raise Refused("STYLE_REFERENCE_OUT_OF_RANGE", 7, view=v, widget=i,
                              style=item["style_index"])
            if item["channel_count"] not in CHANNEL_COUNTS[kind]:
                raise Refused("CHANNEL_COUNT_INVALID", 7, view=v, widget=i)
            count = item["reference_point_count"]
            if count and (kind != XY or count > POINTS_PER_WIDGET):
                raise Refused("REFERENCE_COUNT_INVALID", 7, view=v, widget=i)
            bounds = item["bounds"]
            if bounds["width"] == 0 or bounds["height"] == 0:
                raise Refused("BOUNDS_INVALID", 7, view=v, widget=i)
            if (bounds["x"] + bounds["width"] > panel_width or
                    bounds["y"] + bounds["height"] > panel_height):
                raise Refused("BOUNDS_OUTSIDE_PANEL", 7, view=v, widget=i)
        if sum(item["channel_count"] for item in view["widgets"]) != len(view["channels"]):
            raise Refused("CHANNELS_MISMATCH", 7, view=v)
        if (sum(item["reference_point_count"] for item in view["widgets"]) !=
                len(view["reference_points"])):
            raise Refused("REFERENCE_POINTS_MISMATCH", 7, view=v)

    # 8. Each channel. The rules after LAMP_CHANNEL_INVALID that read a numeric field do not run
    # on a lamp channel: LAMP_CHANNEL_INVALID has already found every one unset.
    for v, view in enumerate(views):
        first = {}
        for i, c, kind, entry in channels_of(view):
            index = dict(view=v, widget=i, channel=c)
            if entry["signal_name"] == "":
                raise Refused("SIGNAL_NAME_REQUIRED", 8, **index)
            if entry["source_unit"] == "":
                raise Refused("SOURCE_UNIT_REQUIRED", 8, **index)
            if kind == LAMP:
                if (entry["source_unit"] != "bool" or number(entry["unit"], UNIT_NAMES) != 0 or
                        any(is_set(entry[name]) for name in NUMERIC) or entry["decimals"] or
                        any(entry[name] is not None for name in OPTIONAL)):
                    raise Refused("LAMP_CHANNEL_INVALID", 8, **index)
                continue
            if number(entry["unit"], UNIT_NAMES) == 0:
                raise Refused("DISPLAY_UNIT_REQUIRED", 8, **index)
            if not finite(entry["gain"]) or entry["gain"] == 0.0 or not finite(entry["offset"]):
                raise Refused("CONVERSION_INVALID", 8, **index)
            low, high = entry["minimum"], entry["maximum"]
            if not finite(low) or not finite(high) or low >= high:
                raise Refused("SCALE_INVALID", 8, **index)
            if entry["decimals"] > 3:
                raise Refused("DECIMALS_INVALID", 8, **index)
            if max(width(low, entry["decimals"]), width(high, entry["decimals"])) > 5:
                raise Refused("VALUE_TOO_WIDE", 8, **index)
            if not finite(entry["dirty_epsilon"]) or entry["dirty_epsilon"] < 0.0:
                raise Refused("DIRTY_EPSILON_INVALID", 8, **index)
            for name in ("warn_lo", "warn_hi"):
                value = entry[name]
                if value is None:
                    continue
                if (not finite(value) or not low <= value <= high or kind == GFORCE or
                        (kind == COLUMNS and c != 0)):
                    raise Refused("THRESHOLD_INVALID", 8, **index)
            if (entry["warn_lo"] is not None and entry["warn_hi"] is not None and
                    entry["warn_lo"] >= entry["warn_hi"]):
                raise Refused("THRESHOLD_INVALID", 8, **index)
            for name, rule in (("target", "TARGET_INVALID"), ("origin", "ORIGIN_INVALID")):
                value = entry[name]
                if value is None:
                    continue
                if (not finite(value) or not low <= value <= high or
                        kind not in (DIAL, BAR, DUAL)):
                    raise Refused(rule, 8, **index)
            if kind == COLUMNS:
                if c == 0:
                    first[i] = entry
                elif any(entry[name] != first[i][name] for name in
                         ("source_unit", "unit", "gain", "offset", "minimum", "maximum",
                          "decimals", "dirty_epsilon")):
                    raise Refused("COLUMNS_MISMATCH", 8, **index)

    # 9. Each widget. An xy run's x is in channel 0's scale and its y in channel 1's.
    for v, view in enumerate(views):
        channel_spans = spans(view["widgets"], "channel_count", len(view["channels"]))
        point_spans = spans(view["widgets"], "reference_point_count",
                            len(view["reference_points"]))
        for i, item in enumerate(view["widgets"]):
            kind = number(item["kind"], KINDS)
            if item["variant"] not in VARIANTS.get(kind, (0,)):
                raise Refused("VARIANT_INVALID", 9, view=v, widget=i)
            if item["param"] != 0 and item["param"] not in PARAMS.get(kind, ()):
                raise Refused("PARAM_INVALID", 9, view=v, widget=i)
            start, end = point_spans[i]
            if start == end:
                continue
            x_axis, y_axis = view["channels"][channel_spans[i][0]:channel_spans[i][1]]
            previous = None
            for entry in view["reference_points"][start:end]:
                x, y = entry["x"], entry["y"]
                if (not finite(x) or not finite(y) or
                        not x_axis["minimum"] <= x <= x_axis["maximum"] or
                        not y_axis["minimum"] <= y <= y_axis["maximum"] or
                        (previous is not None and x < previous)):
                    raise Refused("REFERENCE_RUN_INVALID", 9, view=v, widget=i)
                previous = x

    # 10. Text grammars: a view's channels, then its name; the hardware string last.
    for v, view in enumerate(views):
        for i, c, _, entry in channels_of(view):
            index = dict(view=v, widget=i, channel=c)
            if not IDENT.match(entry["signal_name"]):
                raise Refused("SIGNAL_NAME_INVALID", 10, **index)
            if not UNIT.match(entry["source_unit"]):
                raise Refused("SOURCE_UNIT_INVALID", 10, **index)
            if not printable(entry["label"], 0, LABEL_BYTES):
                raise Refused("LABEL_INVALID", 10, **index)
        if not printable(view["name"], 1, VIEW_NAME_BYTES):
            raise Refused("VIEW_NAME_INVALID", 10, view=v)

    # 11. A known active signal of the wrong type or unit: refused at install, UNAVAILABLE at
    # boot. An unknown or retired one is UNAVAILABLE at both, and never refuses.
    unavailable = []
    for v, view in enumerate(views):
        for i, c, kind, entry in channels_of(view):
            signal = signals.get(entry["signal_name"])
            if signal is None or signal["status"] != "active":
                unavailable.append([v, i, c])
                continue
            if signal["type"] != SIGNAL_TYPE[kind]:
                if stage == "install":
                    raise Refused("SIGNAL_TYPE_MISMATCH", 11, view=v, widget=i, channel=c)
                unavailable.append([v, i, c])
            elif signal["unit"] != entry["source_unit"]:
                if stage == "install":
                    raise Refused("SOURCE_UNIT_MISMATCH", 11, view=v, widget=i, channel=c)
                unavailable.append([v, i, c])
    if stage == "install":
        return {"accepted": True}
    return {"accepted": True, "dictionary_current": dictionary_current,
            "unavailable_channels": unavailable}


# docs/17 § Object transfer and layout install, the CommitObjectTransfer outcomes. docs/14's
# format 2 section: every new rule is INVALID_ARGUMENT / BUNDLE_CONTENT_INVALID.
COMMIT = {"DECODE_FAILED": ("INVALID_ARGUMENT", "MALFORMED_PAYLOAD"),
          "FORMAT_UNSUPPORTED": ("UNSUPPORTED", "UNSUPPORTED_BUNDLE_FORMAT"),
          "DEVICE_MISMATCH": ("INVALID_ARGUMENT", "WRONG_TARGET"),
          "HARDWARE_MISMATCH": ("INVALID_ARGUMENT", "WRONG_TARGET"),
          "DISPLAY_PROFILE_MISMATCH": ("INVALID_ARGUMENT", "WRONG_TARGET"),
          "DICTIONARY_MISMATCH": ("WRONG_STATE", "DICTIONARY_MISMATCH")}

# Rules of the list no valid encoding can reach first. None: format 2 dropped format 1's
# HARDWARE_INVALID, which step 3's HARDWARE_MISMATCH always reached first.
UNREACHABLE = set()

# Step 6 names these format 1 rules without spelling them.
FORMAT_1_NAMES_IN_STEP_6 = {"DEFAULT_VIEW_OUT_OF_RANGE", "STYLE_REFERENCE_OUT_OF_RANGE",
                            "DECIMALS_INVALID", "BOUNDS_INVALID"}


def ordered_list():
    """{step: [rules]} from the section's list, the rules being its backticked names."""
    section = format_2_section()
    start = section.index("**What makes a format 2 bundle invalid.**")
    end = section.index("A refused commit's", start)
    steps = {}
    current = None
    for line in section[start:end].splitlines():
        match = re.match(r"(\d+)\. ", line)
        if match:
            current = int(match.group(1))
            steps[current] = []
        if current is not None:
            steps[current].extend(re.findall(r"`([A-Z][A-Z0-9_]+)`", line))
    return steps


def proto_enum(name):
    body = re.search(r"enum " + name + r" \{(.*?)\}", support.read(PROTO), re.S).group(1)
    return {int(value): key for key, value in re.findall(r"(\w+) = (\d+);", body)}


class DisplayBundleV2VectorTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if shutil.which("protoc") is None:
            raise unittest.SkipTest("protoc is not on PATH")
        cls.vector = load(VECTOR)
        authority = load(AUTHORITY)
        cls.statuses = authority["status_codes"]
        cls.details = authority["detail_codes"]
        fixture = cls.vector["fixture"]
        cls.dictionary_sha256 = fixture["dictionary"]["sha256_hex"]
        cls.signals = parse_dictionary(fixture["dictionary"]["canonical_text"])
        cls.devices = fixture["devices"]
        cls.image = fixture["image"]

    def all_cases(self):
        for group in ("encode", "decode_only", "refused", "dictionary"):
            for entry in self.vector[group]:
                yield group, entry

    def expected_verdict(self, data, stage, device):
        try:
            return judge(data, stage, device, self.dictionary_sha256, self.signals, self.image)
        except Refused as refusal:
            verdict = {"accepted": False, "rule": refusal.rule, "step": refusal.step,
                       "indices": refusal.indices}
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
                          "map_kpa": ("active", "f32", "kPa"),
                          "mil_on": ("active", "bool", "bool"),
                          "old_boost": ("retired", "f32", "kPa"),
                          "vehicle_speed": ("active", "f32", "kph"),
                          "throttle_pct": ("active", "f32", "pct"),
                          "intake_air_c": ("active", "f32", "degC"),
                          "control_module_voltage_v": ("active", "f32", "V")})

    def test_the_devices_are_the_two_round_143_gauges(self):
        self.assertEqual(sorted(device["panel"] for device in self.devices.values()),
                         ["DISPLAY_PROFILE_WAVESHARE_143_CO5300",
                          "DISPLAY_PROFILE_WAVESHARE_143_SH8601"])

    def test_the_image_supports_every_value_display_proto_lists(self):
        self.assertEqual(proto_enum("WidgetKind"), KINDS)
        self.assertEqual(proto_enum("DisplayProfile"), PROFILES)
        self.assertEqual(proto_enum("GaugeStyle"), STYLE_NAMES)
        self.assertEqual(proto_enum("ValueFont"), FONT_NAMES)
        self.assertEqual(proto_enum("DisplayUnit"), UNIT_NAMES)
        self.assertEqual(sum(proto_enum("WidgetFlag")), WIDGET_FLAGS)
        self.assertEqual(self.image["gauge_styles"], [STYLE_NAMES[i] for i in range(1, 8)])
        self.assertEqual(self.image["value_fonts"], [FONT_NAMES[i] for i in range(1, 20)])
        self.assertEqual(self.image["display_units"], [UNIT_NAMES[i] for i in range(15)])

    def test_every_hex_reencodes_and_every_digest_recomputes(self):
        for group, entry in self.all_cases():
            label = group + "/" + entry["name"]
            data = bytes.fromhex(entry["hex"])
            self.assertEqual(len(data), entry["encoded_size"], label)
            self.assertEqual(hashlib.sha256(data).hexdigest(), entry["sha256_hex"], label)
            from_text = protoc_encode(entry["protoc_text"], entry.get("protoc_message", V2_MESSAGE))
            if "payload_note" not in entry:
                self.assertEqual(from_text.hex(), entry["hex"], label)
            elif entry["name"] == "truncated":
                self.assertEqual(data, from_text[:-1], label)
            elif entry["name"] == "wrong_wire_type":
                self.assertEqual(from_text[:2], bytes.fromhex("0802"), label)
                self.assertEqual(data, bytes.fromhex("0a0102") + from_text[2:], label)
            else:
                # Built by hand around protoc's output: it must decode to the same model as
                # its protoc_text, and must not be those bytes.
                self.assertNotEqual(data, from_text, label)
                self.assertEqual(as_model(decode("DisplayBundleV2", data)),
                                 as_model(decode("DisplayBundleV2", from_text)), label)

    def test_every_model_is_what_its_bytes_decode_to(self):
        for group, entry in self.all_cases():
            if "model" not in entry:
                continue
            label = group + "/" + entry["name"]
            data = bytes.fromhex(entry["hex"])
            # Unbounded: an over-bound case still has a model, it just does not fit the Gauge.
            decoded = as_model(decode("DisplayBundleV2", data, bounded=False))
            self.assertTrue(same_floats(decoded, entry["model"]),
                            "{0}: decodes to\n{1}\nnot\n{2}".format(
                                label, json.dumps(decoded), json.dumps(entry["model"])))

    def test_no_encode_case_holds_negative_zero(self):
        for entry in self.vector["encode"]:
            self.assertFalse(holds_negative_zero(entry["model"]), entry["name"])
        names = [entry["name"] for entry in self.vector["decode_only"]
                 if holds_negative_zero(entry["model"])]
        self.assertEqual(names, ["negative_zero_minimum"])

    def test_every_rounded_ring_screen_is_an_encode_case_with_no_channel_unavailable(self):
        # The screens the owner installs. Their verdicts are judged with the rest; here only
        # that each screen has its case, on the MVP board, and that every channel resolves.
        directory = os.path.join(support.SCHEMA_DIR, "gauge_catalogue", "screens", "rounded_ring")
        screens = sorted("schema/gauge_catalogue/screens/rounded_ring/" + name
                         for name in os.listdir(directory) if name.endswith(".json"))
        cases = {entry["catalogue_screen"]: entry for entry in self.vector["encode"]
                 if "catalogue_screen" in entry}
        self.assertEqual(sorted(cases), screens)
        self.assertEqual(len(screens), 6)
        for path, entry in cases.items():
            screen = load(os.path.join(support.REPO_ROOT, path))
            self.assertEqual(entry["device"], "gauge_143_co5300", path)
            self.assertEqual(entry["verdicts"]["boot"]["unavailable_channels"], [], path)
            self.assertEqual(sum(len(view["channels"]) for view in entry["model"]["views"]),
                             screen["channel_count"], path)

    def test_the_format_1_bundle_is_format_1s_message(self):
        # D-105: display.proto no longer has format 1, so these bytes are checked here against
        # D-094's message, read by the same reader with format 1's field table.
        entry = [item for item in self.vector["refused"] if item["name"] == "format_1_bundle"][0]
        data = bytes.fromhex(entry["hex"])
        decoded = as_model(decode("DisplayBundle", data, table=FORMAT_1_FIELDS))
        self.assertTrue(same_floats(decoded, entry["format_1_model"]),
                        "decodes to\n{0}\nnot\n{1}".format(json.dumps(decoded),
                                                           json.dumps(entry["format_1_model"])))
        self.assertEqual(decoded["format_version"], 1)
        self.assertEqual(len(decoded["views"][0]["widgets"]), 1)

    def test_an_optional_float_of_zero_is_on_the_wire(self):
        # kind_dial's origin is 0 and present: field 14, fixed32 0 (75 00 00 00 00).
        entry = [item for item in self.vector["encode"] if item["name"] == "kind_dial"][0]
        self.assertEqual(entry["model"]["views"][0]["channels"][0]["origin"], 0.0)
        self.assertIn("7500000000", entry["hex"])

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
        for entry in self.vector["refused"]:
            self.assertFalse(entry["verdicts"]["install"]["accepted"], entry["name"])
        for entry in self.vector["dictionary"]:
            self.assertTrue(entry["verdicts"]["boot"]["accepted"], entry["name"])
            self.assertTrue(entry["verdicts"]["boot"]["unavailable_channels"], entry["name"])

    def test_every_rule_of_the_ordered_list_is_reached(self):
        steps = ordered_list()
        self.assertEqual(sorted(steps), list(range(1, 12)))
        listed = {rule for rules in steps.values() for rule in rules}
        reached = {entry["verdicts"][stage]["rule"]
                   for _, entry in self.all_cases() for stage in ("install", "boot")
                   if not entry["verdicts"][stage]["accepted"]}
        self.assertEqual(reached, listed - UNREACHABLE)
        self.assertTrue(UNREACHABLE <= listed)

    def test_each_refusal_names_a_rule_of_its_step(self):
        steps = ordered_list()
        for _, entry in self.all_cases():
            for stage in ("install", "boot"):
                verdict = entry["verdicts"][stage]
                if verdict["accepted"]:
                    continue
                allowed = set(steps[verdict["step"]])
                if verdict["step"] == 6:
                    allowed |= FORMAT_1_NAMES_IN_STEP_6
                self.assertIn(verdict["rule"], allowed, entry["name"])

    def test_the_refused_cases_follow_the_list(self):
        order = [entry["verdicts"]["install"]["step"] for entry in self.vector["refused"]]
        self.assertEqual(order, sorted(order))

    def test_boot_skips_steps_4_and_11(self):
        for _, entry in self.all_cases():
            boot = entry["verdicts"]["boot"]
            if not boot["accepted"]:
                self.assertNotIn(boot["step"], (4, 11), entry["name"])
            install = entry["verdicts"]["install"]
            if not install["accepted"] and install["step"] in (4, 11):
                self.assertTrue(boot["accepted"], entry["name"])

    # The bounds -----------------------------------------------------------------------------

    def test_the_sections_bounds_are_display_options(self):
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
        format_2 = {key: value for key, value in stated.items() if key[0] in FIELDS}
        self.assertEqual(format_2, table)

    def test_the_bounds_are_the_sections_sentences(self):
        section = " ".join(format_2_section().split())
        for sentence in (
                "Labels are {0} bytes, signal names {1} and source units {2}".format(
                    LABEL_BYTES, SIGNAL_NAME_BYTES, SOURCE_UNIT_BYTES),
                "A view has {0} widgets, {1} channels and {2} reference points (two runs of "
                "{3})".format(WIDGETS_PER_VIEW, CHANNELS_PER_VIEW, POINTS_PER_VIEW,
                              POINTS_PER_WIDGET),
                "at most {0} reference points".format(POINTS_PER_WIDGET),
                "A bundle has {0} style records and {1} views".format(STYLES, VIEWS),
                "`obduck_display_DisplayBundleV2_size`, 31,308 bytes"):
            self.assertIn(sentence, section)
        format_1 = " ".join(support.read(DOC).split())
        self.assertIn("a view name of {0} and a hardware string of {1}".format(
            VIEW_NAME_BYTES, HARDWARE_BYTES), format_1)

    def test_maximal_is_within_the_largest_encoding(self):
        size = int(re.search(r"#define obduck_display_DisplayBundleV2_size\s+(\d+)",
                             support.read(PB_H)).group(1))
        self.assertEqual(size, self.vector["fixture"]["max_encoded_bytes"])
        maximal = [entry for entry in self.vector["encode"] if entry["name"] == "maximal"][0]
        self.assertEqual(maximal["max_encoded_bytes"], size)
        self.assertLessEqual(maximal["encoded_size"], size)
        model = maximal["model"]
        self.assertEqual(len(model["styles"]), STYLES)
        self.assertEqual(len(model["views"]), VIEWS)
        for view in model["views"]:
            self.assertEqual(len(view["name"]), VIEW_NAME_BYTES)
            self.assertEqual(len(view["widgets"]), WIDGETS_PER_VIEW)
            self.assertEqual(len(view["channels"]), CHANNELS_PER_VIEW)
            self.assertEqual(len(view["reference_points"]), POINTS_PER_VIEW)
            for entry in view["channels"]:
                self.assertEqual(len(entry["label"]), LABEL_BYTES)
                self.assertEqual(len(entry["signal_name"]), SIGNAL_NAME_BYTES)
                self.assertEqual(len(entry["source_unit"]), SOURCE_UNIT_BYTES)
                self.assertTrue(all(name in entry for name in ("warn_lo", "warn_hi")))

    def test_the_commit_answers_use_the_shared_registry(self):
        for _, entry in self.all_cases():
            commit = entry["verdicts"]["install"].get("commit")
            if commit is None:
                continue
            self.assertEqual(self.statuses[commit["status_name"]], commit["status"])
            self.assertEqual(self.details[commit["detail_name"]], commit["detail_code"])


if __name__ == "__main__":
    unittest.main()
