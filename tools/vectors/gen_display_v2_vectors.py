#!/usr/bin/env python3
"""Write schema/testvectors/display_bundle_v2.json, wire-format class 17 (D-100).

    python3 tools/vectors/gen_display_v2_vectors.py            write the vector file
    python3 tools/vectors/gen_display_v2_vectors.py --check    fail if the committed file is stale

Every case is a format 2 bundle model, its protoc text and the bytes `protoc --encode` makes of
that text, judged at the two stages docs/14 names: `install`, a CommitObjectTransfer on the named
fixture Gauge, and `boot`, the Gauge choosing a stored bundle. The verdicts are written below by
hand from docs/14-wire-format.md section "Display bundle format 2 - frozen", never computed by
a codec; tools/tests/test_display_v2_vector.py replays every one through a decoder and validator
of its own, written from the same section. A refused commit answers as docs/17's mapping of
rules to commit answers says (COMMIT_FOR_RULE).

display.proto no longer has format 1's messages (D-105), so the one format 1 bundle here,
`format_1_bundle`, is written field by field by format_1_bytes(), from the message D-094 froze.

Besides display.proto, through protoc, the generator reads the catalogue's rounded_ring example
screens, `schema/gauge_catalogue/screens/rounded_ring/*.json`, and each screen's palette face from
`schema/gauge_styles/<style_id>/style.json`. Every screen becomes one encode case, so `--check`
goes stale when the catalogue changes. A screen is converted to a bundle model here, from docs/14
and the screen notation, never by the Console's `catalogue/screens.ts`: these vectors check that
code, so they must not be written by it. Each screen's verdict is written by hand in
CATALOGUE_VERDICTS, and a screen without one stops the generator.
"""

import argparse
import hashlib
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import display_v2_fixture as fx  # noqa: E402
from vector_common import (  # noqa: E402
    EXIT_FAILED, GeneratorError, REPO_ROOT, SCHEMA_DIR, VECTORS_DIR, f32, f32_bits,
    length_delimited, protoc_encode, varint, write_or_check)

OUT = os.path.join(VECTORS_DIR, "display_bundle_v2.json")
MESSAGE = "obduck.display.DisplayBundleV2"
PROTO = "display.proto"
MAX_ENCODED_BYTES = 31308
CATALOGUE_STYLE = "rounded_ring"
SCREENS_DIR = os.path.join(SCHEMA_DIR, "gauge_catalogue", "screens", CATALOGUE_STYLE)
STYLES_DIR = os.path.join(SCHEMA_DIR, "gauge_styles")

# docs/17's registry numbers, the names usb_authority_v1.json pins.
STATUS = {"OK": 0, "INVALID_ARGUMENT": 1, "UNSUPPORTED": 2, "WRONG_STATE": 3}
DETAIL = {"MALFORMED_PAYLOAD": 6, "WRONG_TARGET": 7, "UNSUPPORTED_BUNDLE_FORMAT": 8,
          "DICTIONARY_MISMATCH": 19, "BUNDLE_CONTENT_INVALID": 23}

# docs/17 § Object transfer and layout install: what a CommitObjectTransfer answers for the
# first rule a bundle breaks. Every rule not listed is BUNDLE_CONTENT_INVALID.
COMMIT_FOR_RULE = {
    "DECODE_FAILED": ("INVALID_ARGUMENT", "MALFORMED_PAYLOAD"),
    "FORMAT_UNSUPPORTED": ("UNSUPPORTED", "UNSUPPORTED_BUNDLE_FORMAT"),
    "DEVICE_MISMATCH": ("INVALID_ARGUMENT", "WRONG_TARGET"),
    "HARDWARE_MISMATCH": ("INVALID_ARGUMENT", "WRONG_TARGET"),
    "DISPLAY_PROFILE_MISMATCH": ("INVALID_ARGUMENT", "WRONG_TARGET"),
    "DICTIONARY_MISMATCH": ("WRONG_STATE", "DICTIONARY_MISMATCH"),
}


# --- Verdicts --------------------------------------------------------------------------------

def unavailable_list(triples):
    return [list(triple) for triple in triples]


def accepted(unavailable=(), dictionary_current=True):
    return {
        "install": {"accepted": True},
        "boot": {"accepted": True, "dictionary_current": dictionary_current,
                 "unavailable_channels": unavailable_list(unavailable)},
    }


def boot_accepted(unavailable=(), dictionary_current=True):
    return accepted(unavailable, dictionary_current)["boot"]


def refusal(rule, step, **indices):
    status, detail = COMMIT_FOR_RULE.get(rule, ("INVALID_ARGUMENT", "BUNDLE_CONTENT_INVALID"))
    return {"accepted": False, "rule": rule, "step": step, "indices": dict(indices),
            "commit": {"status": STATUS[status], "status_name": status,
                       "detail_code": DETAIL[detail], "detail_name": detail}}


def refused(rule, step, **indices):
    """Refused at install and at boot, by the same first rule."""
    install = refusal(rule, step, **indices)
    boot = {key: value for key, value in install.items() if key != "commit"}
    return {"install": install, "boot": boot}


def install_only(rule, step, boot, **indices):
    return {"install": refusal(rule, step, **indices), "boot": boot}


# --- Cases -----------------------------------------------------------------------------------

def encoded(model):
    text = fx.to_protoc_text(model)
    return text, protoc_encode(MESSAGE, PROTO, text)


def case(name, description, model, verdicts, device="gauge_143_co5300", data=None,
         payload_note=None, include_model=True, text=None, message=None, extra=None):
    if text is None:
        text, data_from_text = encoded(model)
    else:
        data_from_text = protoc_encode(message, PROTO, text)
    body = data if data is not None else data_from_text
    entry = {"name": name, "description": description, "device": device}
    if include_model:
        entry["model"] = model
    if message is not None:
        entry["protoc_message"] = message
    entry["protoc_text"] = text
    if payload_note is not None:
        entry["payload_note"] = payload_note
    entry["hex"] = body.hex()
    entry["encoded_size"] = len(body)
    entry["sha256_hex"] = hashlib.sha256(body).hexdigest()
    entry["verdicts"] = verdicts
    if extra:
        entry.update(extra)
    return entry


def single(widget, name="Main"):
    bundle = fx.envelope("gauge_143_co5300")
    bundle["styles"] = [fx.style()]
    bundle["views"] = [fx.view(name, [widget])]
    return bundle


def columns_widget(count=8, style_index=0):
    channels = []
    for index in range(count):
        thresholds = {"warn_lo": 60.0, "warn_hi": 120.0} if index == 0 else {}
        channels.append(fx.coolant_channel(minimum=0.0, maximum=150.0, label="C{0}".format(index + 1),
                                           **thresholds))
    return fx.widget("WIDGET_KIND_COLUMNS", style_index, 33, 100, 400, 266, channels)


def gforce_widget(param=0):
    channels = [fx.channel("accel_lat", "g", "DISPLAY_UNIT_G", -2.0, 2.0, 2, 0.02, label="LAT"),
                fx.channel("accel_long", "g", "DISPLAY_UNIT_G", -2.0, 2.0, 2, 0.02, label="LONG")]
    return fx.widget("WIDGET_KIND_GFORCE", 0, 33, 33, 400, 400, channels,
                     flags=fx.SHOW_VALUE | fx.SHOW_PEAK, param=param)


def strip_widget(param=0):
    return fx.widget("WIDGET_KIND_STRIP", 0, 33, 133, 400, 200,
                     [fx.coolant_channel(warn_hi=110.0)], param=param)


def boost_run(count=51):
    """A recorded boost-against-rpm run: x every 160 rpm, y in 1/64 bar steps."""
    return [fx.point(160.0 * index, -0.5 + 0.046875 * index) for index in range(count)]


def xy_widget(points=None, second=None, x=33, width=400):
    channels = [fx.rpm_channel(), second if second is not None else fx.boost_channel()]
    return fx.widget("WIDGET_KIND_XY", 0, x, 33, width, 400, channels,
                     reference_points=boost_run() if points is None else points)


def coolant_run(count=51):
    return [fx.point(160.0 * index, -30.0 + 3.5 * index) for index in range(count)]


def maximal():
    white = {name: 0xFFFFFF for name in fx.COLOR_FIELDS}
    bundle = fx.envelope("gauge_143_co5300")
    bundle["follow_group"] = True
    bundle["default_view_index"] = 7
    bundle["brightness_percent"] = 100
    bundle["styles"] = [fx.style(fx.GAUGE_STYLES[1 + index % 7], fx.VALUE_FONTS[19 - index],
                                 white, light_face=True) for index in range(16)]
    flags = fx.SHOW_VALUE | fx.SHOW_LABEL | fx.SHOW_PEAK | fx.SHOW_LEVEL_BAR
    for view_index in range(8):
        widgets = []
        for widget_index in range(8):
            channels = []
            for channel_index in range(2):
                tag = "v{0}w{1}c{2}".format(view_index, widget_index, channel_index)
                optional = {"warn_lo": -50.5, "warn_hi": 900.5}
                if widget_index >= 2:
                    optional.update({"target": 500.5, "origin": 0.0})
                channels.append(fx.channel(
                    (tag + "_").ljust(39, "x"), "Unit_abcdef", "DISPLAY_UNIT_COUNT",
                    -99.5, 999.5, 1, 0.5, gain=1.5, offset=2.5,
                    label=("L" + tag + " ~!#$%&").ljust(15, "*"), **optional))
            if widget_index < 2:
                points = [fx.point(-99.5 + 20.0 * index, 10.5 * (index + 1)) for index in range(51)]
                kind = "WIDGET_KIND_XY"
            else:
                points = []
                kind = "WIDGET_KIND_DUAL"
            widgets.append(fx.widget(kind, (view_index * 8 + widget_index) % 16,
                                     200 + widget_index, 200 + view_index, 200, 200, channels,
                                     flags=flags, reference_points=points))
        bundle["views"].append(fx.view("View {0} ".format(view_index).ljust(23, "."), widgets))
    return bundle


def encode_cases():
    cases = []
    cases.append(case(
        "minimal", "One style, one view, one number widget with one channel.",
        fx.minimal_bundle(), accepted()))

    kinds = [
        ("kind_dial",
         "A dial with a 180 degree sweep (variant 1), a threshold, a target, and an origin of 0 "
         "that is present on the wire: a proto3 optional float is written when set, even to 0.",
         fx.widget("WIDGET_KIND_DIAL", 0, 0, 0, 466, 466,
                   [fx.rpm_channel(warn_hi=6500.0, target=7000.0, origin=0.0)], variant=1,
                   flags=fx.SHOW_VALUE | fx.SHOW_LABEL | fx.SHOW_PEAK), ()),
        ("kind_number", "A number with both thresholds.",
         fx.widget("WIDGET_KIND_NUMBER", 0, 83, 183, 300, 100,
                   [fx.coolant_channel(decimals=1, dirty_epsilon=0.5, warn_lo=60.0,
                                       warn_hi=110.0)]), ()),
        ("kind_bar", "A vertical bar (variant 1) with a level bar, a target and an origin.",
         fx.widget("WIDGET_KIND_BAR", 0, 183, 33, 100, 400,
                   [fx.channel("map_kpa", "kPa", "DISPLAY_UNIT_KPA", 0.0, 250.0, 0, 1.0,
                               label="MAP", target=200.0, origin=100.0)], variant=1,
                   flags=fx.SHOW_VALUE | fx.SHOW_LABEL | fx.SHOW_LEVEL_BAR), ()),
        ("kind_lamp",
         "A lamp: source unit bool, no unit, and every numeric field unset, so its channel holds "
         "only a label, a signal name and a source unit on the wire.",
         fx.widget("WIDGET_KIND_LAMP", 0, 183, 183, 100, 100, [fx.lamp_channel(label="MIL")],
                   flags=fx.SHOW_LABEL), ()),
        ("kind_dual",
         "A dual: boost in bar with a target and an origin of 0, and coolant with a target and "
         "an origin.",
         fx.widget("WIDGET_KIND_DUAL", 0, 33, 33, 400, 400,
                   [fx.boost_channel(target=1.2, origin=0.0),
                    fx.coolant_channel(target=90.0, origin=40.0)]), ()),
        ("kind_columns",
         "Columns with 8 channels of identical conversion and scale, differing only in label, "
         "and thresholds on channel 0 only (columns reads channel 0's).",
         columns_widget(), ()),
        ("kind_gforce_param_0",
         "A gforce with param 0, the default trail. Its accel_lat and accel_long are not in the "
         "fixture dictionary, so it installs and both channels show UNAVAILABLE at boot.",
         gforce_widget(0), ((0, 0, 0), (0, 0, 1))),
        ("kind_gforce_param_4", "A gforce with a trail of 4 samples, the lowest non-default.",
         gforce_widget(4), ((0, 0, 0), (0, 0, 1))),
        ("kind_strip_param_0", "A strip with param 0, the default 30 s window.",
         strip_widget(0), ()),
        ("kind_strip_param_300", "A strip with a 300 s window, the highest.",
         strip_widget(300), ()),
        ("kind_xy",
         "An xy of map_kpa in bar against engine_rpm with a 51-point reference run. Its first "
         "point's x is 0 and so absent on the wire.",
         xy_widget(), ()),
    ]
    for name, description, widget, unavailable in kinds:
        cases.append(case(name, description, single(widget), accepted(unavailable)))

    two_runs = single(xy_widget(), "Runs")
    two_runs["views"] = [fx.view("Runs", [
        xy_widget(x=0, width=233),
        xy_widget(coolant_run(), fx.coolant_channel(decimals=1, dirty_epsilon=0.5), x=233,
                  width=233)])]
    cases.append(case(
        "two_xy_102_points",
        "One view with two xy widgets whose 51-point runs share the view's 102 reference "
        "points: widget 0's are points 0 to 50, widget 1's points 51 to 101.",
        two_runs, accepted()))

    sixteen = fx.envelope("gauge_143_co5300")
    sixteen["styles"] = [fx.style(), fx.style("GAUGE_STYLE_TICK_SCALE", "VALUE_FONT_INTER_600")]
    columns_7 = columns_widget(7)
    sixteen["views"] = [
        fx.view("Mixed", [
            columns_7,
            fx.widget("WIDGET_KIND_DUAL", 1, 33, 33, 200, 200,
                      [fx.boost_channel(), fx.coolant_channel()]),
            xy_widget([], x=233, width=200),
            fx.widget("WIDGET_KIND_DIAL", 1, 0, 0, 466, 466, [fx.rpm_channel()]),
            fx.widget("WIDGET_KIND_NUMBER", 0, 133, 333, 200, 80, [fx.coolant_channel()]),
            fx.widget("WIDGET_KIND_BAR", 0, 83, 420, 300, 30, [fx.boost_channel()]),
            strip_widget(60),
            fx.widget("WIDGET_KIND_LAMP", 1, 400, 200, 60, 60, [fx.lamp_channel()],
                      flags=0),
        ]),
        fx.view("Columns", [columns_widget(8), columns_widget(8, 1)]),
    ]
    cases.append(case(
        "sixteen_channels_per_view",
        "Two views whose channel lists hold exactly 16 channels. View 0's eight widgets take "
        "7 (columns), 2 (dual), 2 (xy, no reference run), 1, 1, 1, 1 and 1 (dial, number, bar, "
        "strip, lamp), so its channel 9 is the xy's channel 0. View 1 is two columns of 8. The "
        "lamp's flags are 0 and so absent on the wire: it shows neither value nor label.",
        sixteen, accepted()))

    rounding = single(fx.widget("WIDGET_KIND_NUMBER", 0, 83, 183, 300, 100, [
        fx.coolant_channel(unit="DISPLAY_UNIT_DEGF", gain=1.8, offset=32.0, minimum=0.1,
                           maximum=320.5, decimals=1, dirty_epsilon=0.05)]))
    cases.append(case(
        "float_rounding",
        "Coolant in degF: gain 1.8 is binary32 bits 3fe66666, minimum 0.1 is 3dcccccd and "
        "dirty_epsilon 0.05 is 3d4ccccd. An encoder writes the binary32 nearest the authored "
        "value (Math.fround) and validates that value.",
        rounding, accepted(),
        extra={"authored": {"gain": 1.8, "offset": 32.0, "minimum": 0.1, "maximum": 320.5,
                            "dirty_epsilon": 0.05},
               "float_bits": {"gain": f32_bits(1.8), "offset": f32_bits(32.0),
                              "minimum": f32_bits(0.1), "maximum": f32_bits(320.5),
                              "dirty_epsilon": f32_bits(0.05)}}))

    boost = single(fx.widget("WIDGET_KIND_DIAL", 0, 0, 0, 466, 466,
                             [fx.boost_channel(warn_hi=1.5, target=1.2)]))
    cases.append(case(
        "boost_in_bar",
        "D-100's preset: boost in bar from map_kpa, source unit kPa, gain 0.01 and offset "
        "-1.013, display unit BAR. The scale, threshold and target are in bar.",
        boost, accepted(),
        extra={"authored": {"gain": 0.01, "offset": -1.013},
               "float_bits": {"gain": f32_bits(0.01), "offset": f32_bits(-1.013)}}))

    width = single(fx.widget("WIDGET_KIND_DUAL", 0, 33, 33, 400, 400, [
        fx.rpm_channel(minimum=-9999.0, maximum=99999.4),
        fx.coolant_channel(minimum=-9.99, maximum=99.99, decimals=2, dirty_epsilon=0.01)]))
    cases.append(case(
        "value_width_at_limit",
        "Scales whose widest values take exactly 5 characters: -9999 and 99999 (99999.4 is "
        "binary32 99999.3984375, rounded to 0 decimals), and -9.99 and 99.99 at 2 decimals.",
        width, accepted()))

    edges = single(fx.widget("WIDGET_KIND_DIAL", 0, 0, 0, 466, 466, [
        fx.rpm_channel(warn_lo=0.0, warn_hi=8000.0, target=8000.0, origin=0.0)]))
    cases.append(case(
        "values_at_scale_edges",
        "Thresholds, target and origin exactly at the scale's minimum and maximum. Within the "
        "scale is read as inclusive. warn_lo and origin are 0 and present on the wire.",
        edges, accepted()))

    for percent, note in ((20, "the floor"), (100, "the panel's maximum")):
        bright = fx.minimal_bundle()
        bright["brightness_percent"] = percent
        cases.append(case(
            "brightness_{0}".format(percent),
            "minimal with brightness_percent {0}, {1}. Every other case leaves it 0, unset, "
            "which the wire omits.".format(percent, note),
            bright, accepted()))

    big = maximal()
    every = [(v, w, c) for v in range(8) for w in range(8) for c in range(2)]
    cases.append(case(
        "maximal",
        "8 views of 8 widgets, 16 channels and 102 reference points per view (two xy runs of "
        "51), 16 styles with every colour 0xFFFFFF, and every label, signal name, source unit "
        "and view name at its limit, and the highest brightness, 100. Every channel carries "
        "every float; the six dual widgets' channels also carry a target and an origin. Its "
        "signals are unknown to the fixture, so it installs and every channel shows "
        "UNAVAILABLE.",
        big, accepted(every),
        extra={"max_encoded_bytes": MAX_ENCODED_BYTES,
               "max_note": "obduck_display_DisplayBundleV2_size in display.pb.h. This bundle is "
                           "at or below that bound: the hardware string is the device's own, 20 "
                           "bytes of its 32, the xy channels carry no target or origin, and the "
                           "integers, brightness_percent among them, are not at their widest "
                           "varints."}))
    return cases


def decode_only_cases():
    cases = []
    base = fx.minimal_bundle()
    _, base_data = encoded(base)

    # An unknown top-level field 100 (varint 1), and an unknown field 15 (varint 7) in the
    # channel. The channel is rebuilt around its protoc encoding, so the view and the bundle are
    # re-framed by hand.
    view = base["views"][0]
    _, head = encoded(dict(base, views=[]))
    view_head = protoc_encode("obduck.display.ViewV2", PROTO,
                              " ".join(fx.view_body(view, channels=False)) + "\n")
    channel_bytes = protoc_encode("obduck.display.Channel", PROTO,
                                  " ".join(fx.channel_body(view["channels"][0])) + "\n")
    if head + length_delimited(9, view_head + length_delimited(3, channel_bytes)) != base_data:
        raise GeneratorError("unknown_field_ignored: the hand framing disagrees with protoc")
    channel_with_unknown = channel_bytes + varint((15 << 3) | 0) + varint(7)
    rebuilt_view = view_head + length_delimited(3, channel_with_unknown)
    data = head + length_delimited(9, rebuilt_view) + varint((100 << 3) | 0) + varint(1)
    cases.append(case(
        "unknown_field_ignored",
        "minimal plus an unknown top-level field and an unknown channel field. A decoder skips "
        "both: within a format an unknown field is ignored.",
        base, accepted(), data=data,
        payload_note="protoc_text is the model. hex is protoc's encoding of the bundle without "
                     "views, then field 9 framed by hand around protoc's ViewV2 without its "
                     "channels and its one Channel with field 15 = 7 (78 07) appended, then "
                     "field 100 = 1 (a0 06 01)."))

    negative = fx.minimal_bundle()
    negative["views"][0]["channels"][0]["minimum"] = -0.0
    cases.append(case(
        "negative_zero_minimum",
        "A channel minimum of -0.0, which protoc writes and an encoder that omits defaults does "
        "not. A decoder accepts it: -0.0 is finite and below the maximum, and it is not a "
        "negative value for the width rule, so it is written 0. No encode case holds -0.0.",
        negative, accepted()))

    pieces = []
    for key in ("views", "styles", "default_view_index", "follow_group",
                "dictionary_sha256_hex", "display_profile", "target_hardware",
                "target_device_id_hex", "format_version"):
        if key in ("views", "styles"):
            for item in base[key]:
                pieces.append(encoded({key: [item]})[1])
        elif base.get(key):
            pieces.append(encoded({key: base[key]})[1])
    data = b"".join(pieces)
    cases.append(case(
        "fields_out_of_order",
        "minimal with its top-level fields in reverse field order. It decodes to the same "
        "model, and its SHA-256 differs from minimal's: the hash covers the bytes as sent.",
        base, accepted(), data=data,
        payload_note="The concatenation of protoc's encodings of single-field bundles, from "
                     "field 9 down to field 1.",
        extra={"same_model_as": "minimal",
               "sha256_differs_from": hashlib.sha256(base_data).hexdigest()}))
    return cases


def mutate(builder, edit):
    model = builder()
    edit(model)
    return model


def wid(model, view, index):
    return model["views"][view]["widgets"][index]


def chan(model, view, index, channel):
    """Channel `channel` of widget `index`: the view's list in widget order."""
    widgets = model["views"][view]["widgets"]
    start = sum(item["channel_count"] for item in widgets[:index])
    return model["views"][view]["channels"][start + channel]


def points_of(model, view, index):
    widgets = model["views"][view]["widgets"]
    start = sum(item["reference_point_count"] for item in widgets[:index])
    return model["views"][view]["reference_points"][start:start + widgets[index]["reference_point_count"]]


def rich_with(extra):
    return lambda: fx.rich_bundle(extra())


def format_1_model():
    """D-094's minimal format 1 bundle on the MVP board: one style, one view, one number widget.

    The model is shaped like format 1's `obduck.display.DisplayBundle`, with proto field names,
    bytes as `<field>_hex` and enums by name, as class 14 wrote it."""
    bundle = fx.envelope("gauge_143_co5300")
    colors = {name: fx.PALETTE[name] for name in FORMAT_1_COLORS}
    return {
        "format_version": 1,
        "target_device_id_hex": bundle["target_device_id_hex"],
        "target_hardware": bundle["target_hardware"],
        "display_profile": bundle["display_profile"],
        "dictionary_sha256_hex": bundle["dictionary_sha256_hex"],
        "follow_group": False,
        "default_view_index": 0,
        "styles": [{"kind": "WIDGET_KIND_NUMBER", "colors": colors}],
        "views": [{"name": "Main", "widgets": [{
            "kind": "WIDGET_KIND_NUMBER", "style_index": 0, "label": "RPM",
            "signal": {"signal_name": "engine_rpm", "expected_unit": "rpm"},
            "scale": {"minimum": 0.0, "maximum": f32(8000.0), "decimals": 0,
                      "dirty_epsilon": f32(25.0)},
            "bounds": {"x": 83, "y": 183, "width": 300, "height": 100}}]}],
    }


# Format 1's message as D-094 froze it: the five colour roles, and the field numbers of each
# message, which format 2 reserves where it does not reuse them with the same meaning.
FORMAT_1_COLORS = ("background_rgb", "foreground_rgb", "accent_rgb", "muted_rgb", "warning_rgb")
FORMAT_1_KINDS = {"WIDGET_KIND_DIAL": 1, "WIDGET_KIND_NUMBER": 2, "WIDGET_KIND_BAR": 3,
                  "WIDGET_KIND_LAMP": 4}


def _varint_field(number, value):
    return varint(number << 3) + varint(value) if value else b""


def _float_field(number, value):
    return varint((number << 3) | 5) + struct.pack("<f", value) if value != 0.0 else b""


def _text_field(number, value):
    return length_delimited(number, value.encode("ascii")) if value else b""


def format_1_bytes(bundle):
    """A format 1 model's bytes as protoc writes them: field-number order, defaults omitted,
    and every style's `colors` and every widget's `signal`, `scale` and `bounds` present."""
    out = _varint_field(1, bundle["format_version"])
    out += length_delimited(2, bytes.fromhex(bundle["target_device_id_hex"]))
    out += _text_field(3, bundle["target_hardware"])
    out += _varint_field(4, fx.PROFILES[bundle["display_profile"]])
    out += length_delimited(5, bytes.fromhex(bundle["dictionary_sha256_hex"]))
    out += _varint_field(6, int(bundle["follow_group"]))
    out += _varint_field(7, bundle["default_view_index"])
    for item in bundle["styles"]:
        colors = b"".join(_varint_field(number, item["colors"][name])
                          for number, name in enumerate(FORMAT_1_COLORS, 1))
        out += length_delimited(8, _varint_field(1, FORMAT_1_KINDS[item["kind"]]) +
                                length_delimited(2, colors))
    for view in bundle["views"]:
        body = _text_field(1, view["name"])
        for item in view["widgets"]:
            signal = item["signal"]
            scale = item["scale"]
            bounds = item["bounds"]
            widget = _varint_field(1, FORMAT_1_KINDS[item["kind"]])
            widget += _varint_field(2, item["style_index"])
            widget += _text_field(3, item["label"])
            widget += length_delimited(4, _text_field(1, signal["signal_name"]) +
                                       _text_field(2, signal["expected_unit"]))
            widget += length_delimited(5, _float_field(1, scale["minimum"]) +
                                       _float_field(2, scale["maximum"]) +
                                       _varint_field(3, scale["decimals"]) +
                                       _float_field(4, scale["dirty_epsilon"]))
            widget += length_delimited(6, b"".join(
                _varint_field(number, bounds[name])
                for number, name in enumerate(("x", "y", "width", "height"), 1)))
            body += length_delimited(2, widget)
        out += length_delimited(9, body)
    return out


def format_1_as_format_2(bundle):
    """What a format 1 bundle decodes to as a DisplayBundleV2: a style's kind (field 1) and a
    widget's label, signal and scale (3, 4 and 5) are reserved in format 2 and skipped."""
    model = {key: bundle[key] for key in ("format_version", "target_device_id_hex",
                                          "target_hardware", "display_profile",
                                          "dictionary_sha256_hex", "follow_group",
                                          "default_view_index")}
    model["brightness_percent"] = 0
    model["styles"] = []
    for item in bundle["styles"]:
        colors = {name: item["colors"].get(name, 0) for name in fx.COLOR_FIELDS}
        model["styles"].append({"colors": colors, "style": "GAUGE_STYLE_UNSPECIFIED",
                                "value_font": "VALUE_FONT_UNSPECIFIED", "light_face": False})
    model["views"] = []
    for item in bundle["views"]:
        widgets = [{"kind": entry["kind"], "style_index": entry["style_index"],
                    "bounds": dict(entry["bounds"]), "channel_count": 0, "variant": 0,
                    "flags": 0, "param": 0, "reference_point_count": 0}
                   for entry in item["widgets"]]
        model["views"].append({"name": item["name"], "widgets": widgets, "channels": [],
                               "reference_points": []})
    return model


def refused_cases():
    rich = fx.rich_bundle
    cases = []

    def add(name, description, model, verdicts, **keywords):
        cases.append(case(name, description, model, verdicts, **keywords))

    # 1. Decoding within display.options.
    _, minimal_data = encoded(fx.minimal_bundle())
    add("truncated", "minimal without its last byte.", fx.minimal_bundle(),
        refused("DECODE_FAILED", 1), data=minimal_data[:-1], include_model=False,
        payload_note="protoc's encoding of protoc_text with the last byte removed.")
    if minimal_data[:2] != bytes.fromhex("0802"):
        raise GeneratorError("wrong_wire_type: minimal does not start with format_version 2")
    add("wrong_wire_type",
        "format_version (field 1, varint) sent as a length-delimited field.",
        fx.minimal_bundle(), refused("DECODE_FAILED", 1),
        data=bytes.fromhex("0a0102") + minimal_data[2:], include_model=False,
        payload_note="protoc's encoding of protoc_text with its first field, 08 02, replaced "
                     "by 0a 01 02.")

    def seventeen_channels(model):
        model["views"][1] = fx.view("Status", [columns_widget(8), columns_widget(8),
                                               fx.rich_widgets()[0]])
    add("seventeen_channels",
        "A view whose widgets take 8, 8 and 1 channels: 17, one over the view's bound. The "
        "counts add up, so the bound is the only defect.",
        mutate(rich, seventeen_channels), refused("DECODE_FAILED", 1))

    def hundred_and_three_points(model):
        model["views"][1] = fx.view("Runs", [xy_widget(), xy_widget(),
                                             xy_widget(boost_run(1))])
    add("hundred_and_three_points",
        "A view with three xy widgets whose runs are 51, 51 and 1 points: 103, one over the "
        "view's bound.",
        mutate(rich, hundred_and_three_points), refused("DECODE_FAILED", 1))

    def nine_widgets(model):
        model["views"][1] = fx.view("Status", [fx.rich_widgets()[0] for _ in range(9)])
    add("nine_widgets", "9 widgets in one view, one over the bound.", mutate(rich, nine_widgets),
        refused("DECODE_FAILED", 1))

    def nine_views(model):
        model["views"] = [fx.view("View {0}".format(index), []) for index in range(9)]
    add("nine_views", "9 views, one over the bound.", mutate(rich, nine_views),
        refused("DECODE_FAILED", 1))

    def seventeen_styles(model):
        model["styles"] = [fx.style() for _ in range(17)]
    add("seventeen_styles", "17 style records, one over the bound.",
        mutate(rich, seventeen_styles), refused("DECODE_FAILED", 1))

    def long_signal(model):
        chan(model, 1, 1, 1)["signal_name"] = "c" * 40
    add("signal_name_40_bytes", "A 40-byte signal name, one over the bound.",
        mutate(rich, long_signal), refused("DECODE_FAILED", 1))

    def long_source_unit(model):
        chan(model, 1, 1, 1)["source_unit"] = "u" * 12
    add("source_unit_12_bytes", "A 12-byte source unit, one over the bound.",
        mutate(rich, long_source_unit), refused("DECODE_FAILED", 1))

    def long_label(model):
        chan(model, 1, 1, 1)["label"] = "L" * 16
    add("label_16_bytes", "A 16-byte channel label, one over the bound.",
        mutate(rich, long_label), refused("DECODE_FAILED", 1))

    # 2. Format.
    format_1 = format_1_model()
    add("format_1_bundle",
        "A minimal format 1 bundle, as a Gauge flashed over format 1 firmware may still hold, "
        "on the same Gauge. As a DisplayBundleV2 it decodes, since format 1's other field "
        "numbers are reserved in format 2 and skipped, and is refused at the format check. "
        "model is that format 2 reading; format_1_model is the bundle as format 1 reads it.",
        format_1_as_format_2(format_1), refused("FORMAT_UNSUPPORTED", 2),
        data=format_1_bytes(format_1),
        payload_note="protoc_text is the model, the format 2 reading. hex is format_1_model "
                     "written field by field as format 1's DisplayBundle, which display.proto "
                     "no longer has: field-number order, defaults omitted, a style's kind as "
                     "field 1, and a widget's label, signal and scale as fields 3, 4 and 5.",
        extra={"format_1_model": format_1})

    def format_version(value):
        def edit(model):
            model["format_version"] = value
        return edit
    add("format_0", "format_version absent, so 0.", mutate(rich, format_version(0)),
        refused("FORMAT_UNSUPPORTED", 2))
    add("format_3", "format_version 3.", mutate(rich, format_version(3)),
        refused("FORMAT_UNSUPPORTED", 2))

    # 3. Identity.
    def short_id(model):
        model["target_device_id_hex"] = model["target_device_id_hex"][:30]
    add("device_id_15_bytes", "A 15-byte target_device_id.", mutate(rich, short_id),
        refused("ID_INVALID", 3))

    def zero_id(model):
        model["target_device_id_hex"] = "00" * 16
    add("device_id_all_zero", "A target_device_id of 16 zero bytes.", mutate(rich, zero_id),
        refused("ID_INVALID", 3))

    def short_dictionary(model):
        model["dictionary_sha256_hex"] = model["dictionary_sha256_hex"][:62]
    add("dictionary_sha256_31_bytes", "A 31-byte dictionary_sha256.",
        mutate(rich, short_dictionary), refused("ID_INVALID", 3))

    def other_device(model):
        model["target_device_id_hex"] = fx.STRANGER_DEVICE_ID_HEX
    add("another_device", "A bundle for another Gauge.", mutate(rich, other_device),
        refused("DEVICE_MISMATCH", 3))

    def other_hardware(model):
        model["target_hardware"] = fx.HARDWARE_OTHER
    add("another_hardware", "Another board's hardware string.", mutate(rich, other_hardware),
        refused("HARDWARE_MISMATCH", 3))

    def profile(value):
        def edit(model):
            model["display_profile"] = value
        return edit
    add("display_profile_0", "display_profile absent, so UNSPECIFIED.",
        mutate(rich, profile("DISPLAY_PROFILE_UNSPECIFIED")), refused("PROFILE_UNKNOWN", 3))
    add("display_profile_3",
        "The portrait 1.64 V1 profile, which format 1 decodes and format 2 refuses.",
        mutate(rich, profile("DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1")),
        refused("PROFILE_UNKNOWN", 3))
    add("display_profile_4", "The portrait 1.64 V2 profile.",
        mutate(rich, profile("DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2")),
        refused("PROFILE_UNKNOWN", 3))
    add("display_profile_6", "A display profile value no format 2 Gauge knows.",
        mutate(rich, profile(6)), refused("PROFILE_UNKNOWN", 3))
    add("another_panel",
        "A bundle compiled for the SH8601 panel, on the CO5300 Gauge. Refused at install; at "
        "boot the panel is not checked again, so a stored copy is used.",
        mutate(rich, profile("DISPLAY_PROFILE_WAVESHARE_143_SH8601")),
        install_only("DISPLAY_PROFILE_MISMATCH", 3, boot_accepted()))
    add("profile_5_on_a_143_gauge",
        "Profile 5, the 1.75 inch board, which display.proto does not name yet, on the 1.43 "
        "CO5300 Gauge. A known format 2 profile, so not PROFILE_UNKNOWN; another panel at "
        "install; at boot unchecked, with 466 x 466 geometry like the 1.43's.",
        mutate(rich, profile(fx.PROFILE_175)),
        install_only("DISPLAY_PROFILE_MISMATCH", 3, boot_accepted()))

    # 4. The dictionary, at install only.
    def other_dictionary(model):
        model["dictionary_sha256_hex"] = fx.OTHER_SHA256
    add("another_dictionary",
        "A bundle compiled against another dictionary. Refused at install; at boot it is kept "
        "and resolved by name, and GetObjectStatus reports dictionary_current false.",
        mutate(rich, other_dictionary),
        install_only("DICTIONARY_MISMATCH", 4, boot_accepted(dictionary_current=False)))

    # 5. Required submessages.
    def no_colors(model):
        del model["styles"][1]["colors"]
    add("missing_colors", "A style with no colors submessage.", mutate(rich, no_colors),
        refused("FIELD_MISSING", 5, style=1))

    def no_bounds(model):
        del wid(model, 1, 1)["bounds"]
    add("missing_bounds", "A widget with no bounds.", mutate(rich, no_bounds),
        refused("FIELD_MISSING", 5, view=1, widget=1))

    # 6. Values out of range before narrowing.
    def style_field(name, value):
        def edit(model):
            model["styles"][2][name] = value
        return edit
    add("gauge_style_0", "A style record whose style is absent, so UNSPECIFIED.",
        mutate(rich, style_field("style", "GAUGE_STYLE_UNSPECIFIED")),
        refused("STYLE_UNSUPPORTED", 6, style=2))
    add("gauge_style_8", "A style value display.proto does not list, so the image lacks it.",
        mutate(rich, style_field("style", 8)), refused("STYLE_UNSUPPORTED", 6, style=2))
    add("value_font_0", "A style record whose value font is absent, so UNSPECIFIED.",
        mutate(rich, style_field("value_font", "VALUE_FONT_UNSPECIFIED")),
        refused("VALUE_FONT_UNSUPPORTED", 6, style=2))
    add("value_font_20", "A value font display.proto does not list.",
        mutate(rich, style_field("value_font", 20)),
        refused("VALUE_FONT_UNSUPPORTED", 6, style=2))

    def wide_color(name):
        def edit(model):
            model["styles"][1]["colors"][name] = 0x1000000
        return edit
    add("track_color_above_24_bits", "A track colour of 0x1000000, a role format 2 adds.",
        mutate(rich, wide_color("track_rgb")), refused("STYLE_COLOR_INVALID", 6, style=1))
    add("accent2_color_above_24_bits", "An accent2 colour of 0x1000000.",
        mutate(rich, wide_color("accent2_rgb")), refused("STYLE_COLOR_INVALID", 6, style=1))

    def widget_field(view, index, name, value):
        def edit(model):
            wid(model, view, index)[name] = value
        return edit
    add("widget_kind_0", "A widget whose kind is absent, so UNSPECIFIED.",
        mutate(rich, widget_field(1, 1, "kind", "WIDGET_KIND_UNSPECIFIED")),
        refused("WIDGET_KIND_INVALID", 6, view=1, widget=1))
    add("widget_kind_10", "A widget kind display.proto does not list.",
        mutate(rich, widget_field(1, 1, "kind", 10)),
        refused("WIDGET_KIND_INVALID", 6, view=1, widget=1))

    def channel_field(view, index, channel, **values):
        def edit(model):
            chan(model, view, index, channel).update(values)
        return edit
    add("display_unit_15", "A display unit display.proto does not list.",
        mutate(rich, channel_field(1, 1, 1, unit=15)),
        refused("DISPLAY_UNIT_INVALID", 6, view=1, widget=1, channel=1))
    add("flags_16", "A flags bit, 16, that WidgetFlag does not define.",
        mutate(rich, widget_field(1, 1, "flags", 16 | fx.SHOW_VALUE)),
        refused("FLAGS_INVALID", 6, view=1, widget=1))

    def brightness(value):
        def edit(model):
            model["brightness_percent"] = value
        return edit
    add("brightness_1", "brightness_percent 1, the lowest value that is neither unset nor 20 "
        "to 100.", mutate(rich, brightness(1)), refused("BRIGHTNESS_INVALID", 6))
    add("brightness_19", "brightness_percent 19, one below the floor.",
        mutate(rich, brightness(19)), refused("BRIGHTNESS_INVALID", 6))
    add("brightness_101", "brightness_percent 101, one above 100.",
        mutate(rich, brightness(101)), refused("BRIGHTNESS_INVALID", 6))
    add("brightness_276", "brightness_percent 276, which a byte would read as 20; refused before "
        "narrowing.", mutate(rich, brightness(276)), refused("BRIGHTNESS_INVALID", 6))
    add("brightness_4294967295", "brightness_percent 0xFFFFFFFF, the widest uint32: it decodes, "
        "and step 6 refuses it.", mutate(rich, brightness(0xFFFFFFFF)),
        refused("BRIGHTNESS_INVALID", 6))

    def default_view(value):
        def edit(model):
            model["default_view_index"] = value
        return edit
    add("default_view_256",
        "default_view_index 256, which does not fit the model; refused before narrowing.",
        mutate(rich, default_view(256)), refused("DEFAULT_VIEW_OUT_OF_RANGE", 6))
    add("style_index_256",
        "style_index 256, which does not fit the model's index; refused before narrowing.",
        mutate(rich, widget_field(1, 1, "style_index", 256)),
        refused("STYLE_REFERENCE_OUT_OF_RANGE", 6, view=1, widget=1))
    add("decimals_256",
        "decimals 256, which does not fit the model; refused before narrowing.",
        mutate(rich, channel_field(1, 1, 1, decimals=256)),
        refused("DECIMALS_INVALID", 6, view=1, widget=1, channel=1))

    def bounds(view, index, **values):
        def edit(model):
            wid(model, view, index)["bounds"].update(values)
        return edit
    add("x_32768",
        "x 32768, which does not fit the model's int16; refused before narrowing, so "
        "BOUNDS_INVALID rather than BOUNDS_OUTSIDE_PANEL.",
        mutate(rich, bounds(1, 1, x=32768)), refused("BOUNDS_INVALID", 6, view=1, widget=1))

    # Step 6's order: the styles, then the bundle's own fields, then the views.
    def both(*edits):
        def edit(model):
            for item in edits:
                item(model)
        return edit
    add("brightness_after_styles",
        "brightness_percent 19 and a style whose style is absent. The styles come first, so "
        "STYLE_UNSUPPORTED.",
        mutate(rich, both(brightness(19), style_field("style", "GAUGE_STYLE_UNSPECIFIED"))),
        refused("STYLE_UNSUPPORTED", 6, style=2))
    add("brightness_before_default_view",
        "brightness_percent 19 and default_view_index 256. Both are the bundle's own fields, "
        "judged in the list's order, so BRIGHTNESS_INVALID.",
        mutate(rich, both(brightness(19), default_view(256))), refused("BRIGHTNESS_INVALID", 6))
    add("brightness_before_views",
        "brightness_percent 19 and a widget whose kind is absent. The bundle's own fields come "
        "before the views, so BRIGHTNESS_INVALID.",
        mutate(rich, both(brightness(19),
                          widget_field(1, 1, "kind", "WIDGET_KIND_UNSPECIFIED"))),
        refused("BRIGHTNESS_INVALID", 6))

    # 7. The structure.
    def no_views(model):
        model["views"] = []
    add("no_views", "A bundle with no view.", mutate(rich, no_views),
        refused("VIEW_REQUIRED", 7))
    add("default_view_out_of_range", "default_view_index 2 with two views.",
        mutate(rich, default_view(2)), refused("DEFAULT_VIEW_OUT_OF_RANGE", 7))

    def empty_view_name(model):
        model["views"][1]["name"] = ""
    add("view_name_empty", "A view with no name.", mutate(rich, empty_view_name),
        refused("VIEW_NAME_REQUIRED", 7, view=1))
    add("style_index_out_of_range", "style_index 3 with three styles.",
        mutate(rich, widget_field(1, 1, "style_index", 3)),
        refused("STYLE_REFERENCE_OUT_OF_RANGE", 7, view=1, widget=1, style=3))

    def dial_with_two(model):
        wid(model, 0, 0)["channel_count"] = 2
        model["views"][0]["channels"].append(fx.rpm_channel())
    add("channel_count_2_on_dial",
        "A dial with two channels. The view's list holds both, so the counts add up.",
        mutate(rich, dial_with_two), refused("CHANNEL_COUNT_INVALID", 7, view=0, widget=0))

    def lamp_with_none(model):
        wid(model, 1, 2)["channel_count"] = 0
        del model["views"][1]["channels"][3]
    add("channel_count_0_on_lamp", "A lamp with no channel, and none in the view's list for it.",
        mutate(rich, lamp_with_none), refused("CHANNEL_COUNT_INVALID", 7, view=1, widget=2))
    add("channel_count_1_on_columns", "Columns with one channel.",
        mutate(rich_with(lambda: columns_widget(1)), lambda model: None),
        refused("CHANNEL_COUNT_INVALID", 7, view=1, widget=3))
    add("channel_count_9_on_columns",
        "Columns with 9 channels; the view holds 13, within its 16.",
        mutate(rich_with(lambda: columns_widget(9)), lambda model: None),
        refused("CHANNEL_COUNT_INVALID", 7, view=1, widget=3))

    def xy_with_one(model):
        wid(model, 1, 3)["channel_count"] = 1
        del model["views"][1]["channels"][5]
    add("channel_count_1_on_xy", "An xy with one channel.",
        mutate(rich_with(xy_widget), xy_with_one),
        refused("CHANNEL_COUNT_INVALID", 7, view=1, widget=3))

    def extra_channel(model):
        model["views"][1]["channels"].append(fx.coolant_channel())
    add("channels_do_not_add_up",
        "View 1's counts sum to 4 and its list holds 5 channels.",
        mutate(rich, extra_channel), refused("CHANNELS_MISMATCH", 7, view=1))

    def missing_channel(model):
        del model["views"][1]["channels"][3]
    add("channels_short",
        "View 1's counts sum to 4 and its list holds 3 channels: the lamp's is missing.",
        mutate(rich, missing_channel), refused("CHANNELS_MISMATCH", 7, view=1))

    def dial_with_point(model):
        wid(model, 0, 0)["reference_point_count"] = 1
        model["views"][0]["reference_points"].append(fx.point(1000.0, 1.0))
    add("reference_count_on_dial",
        "A dial with a reference point count of 1, and that point in the view's list.",
        mutate(rich, dial_with_point), refused("REFERENCE_COUNT_INVALID", 7, view=0, widget=0))
    add("reference_count_52_on_xy",
        "An xy with a 52-point run, one over a widget's 51; the view's 102 holds it.",
        mutate(rich_with(lambda: xy_widget(boost_run(52))), lambda model: None),
        refused("REFERENCE_COUNT_INVALID", 7, view=1, widget=3))

    def extra_point(model):
        model["views"][1]["reference_points"].append(fx.point(8000.0, 1.84375))
    add("reference_points_do_not_add_up",
        "An xy whose count is 51, in a view whose list holds 52 points.",
        mutate(rich_with(xy_widget), extra_point),
        refused("REFERENCE_POINTS_MISMATCH", 7, view=1))
    add("width_0", "A widget of width 0.", mutate(rich, bounds(1, 1, width=0)),
        refused("BOUNDS_INVALID", 7, view=1, widget=1))
    add("right_edge_467", "A rectangle whose right edge is 467 on a 466-pixel panel.",
        mutate(rich, bounds(1, 1, x=67)), refused("BOUNDS_OUTSIDE_PANEL", 7, view=1, widget=1))

    # 8. Each channel.
    add("signal_name_empty", "A channel with no signal name.",
        mutate(rich, channel_field(1, 1, 1, signal_name="")),
        refused("SIGNAL_NAME_REQUIRED", 8, view=1, widget=1, channel=1))
    add("source_unit_empty", "A channel with no source unit.",
        mutate(rich, channel_field(1, 1, 0, source_unit="")),
        refused("SOURCE_UNIT_REQUIRED", 8, view=1, widget=1, channel=0))
    add("lamp_source_unit_not_bool", "A lamp channel whose source unit is kPa.",
        mutate(rich, channel_field(1, 2, 0, source_unit="kPa")),
        refused("LAMP_CHANNEL_INVALID", 8, view=1, widget=2, channel=0))
    add("lamp_with_unit", "A lamp channel with display unit COUNT.",
        mutate(rich, channel_field(1, 2, 0, unit="DISPLAY_UNIT_COUNT")),
        refused("LAMP_CHANNEL_INVALID", 8, view=1, widget=2, channel=0))
    add("lamp_with_gain", "A lamp channel with gain 1.",
        mutate(rich, channel_field(1, 2, 0, gain=1.0)),
        refused("LAMP_CHANNEL_INVALID", 8, view=1, widget=2, channel=0))
    add("lamp_with_scale", "A lamp channel with a scale of 0 to 1.",
        mutate(rich, channel_field(1, 2, 0, maximum=1.0)),
        refused("LAMP_CHANNEL_INVALID", 8, view=1, widget=2, channel=0))
    add("threshold_on_lamp",
        "A lamp channel with warn_hi 0, present. THRESHOLD_INVALID names a threshold on a lamp, "
        "but a threshold is a numeric field, so LAMP_CHANNEL_INVALID, earlier in step 8, is "
        "the first rule broken.",
        mutate(rich, channel_field(1, 2, 0, warn_hi=0.0)),
        refused("LAMP_CHANNEL_INVALID", 8, view=1, widget=2, channel=0))
    add("target_on_lamp",
        "A lamp channel with a target. As threshold_on_lamp: LAMP_CHANNEL_INVALID first.",
        mutate(rich, channel_field(1, 2, 0, target=1.0)),
        refused("LAMP_CHANNEL_INVALID", 8, view=1, widget=2, channel=0))
    add("display_unit_missing", "A dial channel with no display unit.",
        mutate(rich, channel_field(0, 0, 0, unit="DISPLAY_UNIT_UNSPECIFIED")),
        refused("DISPLAY_UNIT_REQUIRED", 8, view=0, widget=0, channel=0))
    add("gain_zero", "A gain of 0, so absent on the wire.",
        mutate(rich, channel_field(1, 1, 0, gain=0.0)),
        refused("CONVERSION_INVALID", 8, view=1, widget=1, channel=0))
    add("gain_nan", "A gain of NaN.", mutate(rich, channel_field(1, 1, 0, gain="NaN")),
        refused("CONVERSION_INVALID", 8, view=1, widget=1, channel=0))
    add("offset_infinite", "An offset of -Infinity.",
        mutate(rich, channel_field(1, 1, 0, offset="-Infinity")),
        refused("CONVERSION_INVALID", 8, view=1, widget=1, channel=0))
    add("minimum_nan", "minimum NaN.", mutate(rich, channel_field(1, 1, 1, minimum="NaN")),
        refused("SCALE_INVALID", 8, view=1, widget=1, channel=1))
    add("minimum_equal_maximum", "minimum and maximum both 100.",
        mutate(rich, channel_field(1, 1, 1, minimum=100.0, maximum=100.0)),
        refused("SCALE_INVALID", 8, view=1, widget=1, channel=1))
    add("decimals_4", "decimals 4, one over format 2's 3.",
        mutate(rich, channel_field(1, 0, 0, decimals=4)),
        refused("DECIMALS_INVALID", 8, view=1, widget=0, channel=0))
    add("value_too_wide_6_digits", "A maximum of 100000 at 0 decimals: 6 characters.",
        mutate(rich, channel_field(0, 0, 0, maximum=100000.0)),
        refused("VALUE_TOO_WIDE", 8, view=0, widget=0, channel=0))
    add("value_too_wide_rounds_up",
        "A maximum of 99999.5 at 0 decimals, exact in binary32. Rounded half away from zero it "
        "is 100000: 6 characters.",
        mutate(rich, channel_field(0, 0, 0, maximum=99999.5)),
        refused("VALUE_TOO_WIDE", 8, view=0, widget=0, channel=0))
    add("value_too_wide_negative",
        "A minimum of -9999.5 at 0 decimals: -10000, 6 characters with its sign.",
        mutate(rich, channel_field(0, 0, 0, minimum=-9999.5)),
        refused("VALUE_TOO_WIDE", 8, view=0, widget=0, channel=0))
    add("value_too_wide_decimals",
        "A scale of 0 to 10 at 3 decimals: 0.000 fits, 10.000 is 6 characters.",
        mutate(rich, channel_field(1, 1, 0, minimum=0.0, maximum=10.0, decimals=3)),
        refused("VALUE_TOO_WIDE", 8, view=1, widget=1, channel=0))
    add("value_too_wide_negative_rounds_to_zero",
        "A minimum of -0.0004 at 3 decimals. The doc writes a negative value with a leading "
        "-, so it is -0.000, 6 characters, though it rounds to zero.",
        mutate(rich, channel_field(1, 1, 0, minimum=-0.0004, decimals=3, maximum=2.0)),
        refused("VALUE_TOO_WIDE", 8, view=1, widget=1, channel=0))
    add("epsilon_negative", "dirty_epsilon -1.",
        mutate(rich, channel_field(1, 0, 0, dirty_epsilon=-1.0)),
        refused("DIRTY_EPSILON_INVALID", 8, view=1, widget=0, channel=0))
    add("warn_hi_nan", "warn_hi NaN.", mutate(rich, channel_field(1, 0, 0, warn_hi="NaN")),
        refused("THRESHOLD_INVALID", 8, view=1, widget=0, channel=0))
    add("warn_lo_below_scale", "warn_lo -41 on a scale from -40.",
        mutate(rich, channel_field(1, 0, 0, warn_lo=-41.0)),
        refused("THRESHOLD_INVALID", 8, view=1, widget=0, channel=0))
    add("warn_lo_not_below_warn_hi", "warn_lo equal to warn_hi.",
        mutate(rich, channel_field(1, 0, 0, warn_lo=110.0)),
        refused("THRESHOLD_INVALID", 8, view=1, widget=0, channel=0))

    def gforce_threshold(model):
        chan(model, 1, 3, 1)["warn_hi"] = 1.5
    add("threshold_on_gforce", "A gforce channel with warn_hi 1.5.",
        mutate(rich_with(gforce_widget), gforce_threshold),
        refused("THRESHOLD_INVALID", 8, view=1, widget=3, channel=1))

    def columns_threshold(model):
        chan(model, 1, 3, 1)["warn_hi"] = 120.0
    add("threshold_on_columns_channel_1",
        "Columns whose channel 1 repeats channel 0's warn_hi. Columns reads channel 0's.",
        mutate(rich_with(columns_widget), columns_threshold),
        refused("THRESHOLD_INVALID", 8, view=1, widget=3, channel=1))

    def strip_target(model):
        chan(model, 1, 3, 0)["target"] = 100.0
    add("target_on_strip", "A strip channel with a target.",
        mutate(rich_with(strip_widget), strip_target),
        refused("TARGET_INVALID", 8, view=1, widget=3, channel=0))
    add("target_outside_scale", "A dual channel's target 2.5 on a scale to 2.",
        mutate(rich, channel_field(1, 1, 0, target=2.5)),
        refused("TARGET_INVALID", 8, view=1, widget=1, channel=0))
    add("target_infinite", "A dial target of Infinity.",
        mutate(rich, channel_field(0, 0, 0, target="Infinity")),
        refused("TARGET_INVALID", 8, view=0, widget=0, channel=0))
    add("origin_on_number", "A number channel with an origin.",
        mutate(rich, channel_field(1, 0, 0, origin=0.0)),
        refused("ORIGIN_INVALID", 8, view=1, widget=0, channel=0))
    add("origin_outside_scale", "A dual channel's origin -41 on a scale from -40.",
        mutate(rich, channel_field(1, 1, 1, origin=-41.0)),
        refused("ORIGIN_INVALID", 8, view=1, widget=1, channel=1))

    def columns_edit(channel, **values):
        def edit(model):
            chan(model, 1, 3, channel).update(values)
        return edit
    add("columns_gain_differs", "Columns whose channel 2 has gain 1.8.",
        mutate(rich_with(columns_widget), columns_edit(2, gain=f32(1.8))),
        refused("COLUMNS_MISMATCH", 8, view=1, widget=3, channel=2))
    add("columns_source_unit_differs", "Columns whose channel 1 has source unit degF.",
        mutate(rich_with(columns_widget), columns_edit(1, source_unit="degF")),
        refused("COLUMNS_MISMATCH", 8, view=1, widget=3, channel=1))
    add("columns_decimals_differs",
        "Columns whose channel 7 has 1 decimal. Format 1's scale holds decimals, so a scale "
        "that differs includes them.",
        mutate(rich_with(columns_widget), columns_edit(7, decimals=1)),
        refused("COLUMNS_MISMATCH", 8, view=1, widget=3, channel=7))

    # 9. Each widget.
    add("dial_variant_2", "A dial with variant 2.",
        mutate(rich, widget_field(0, 0, "variant", 2)),
        refused("VARIANT_INVALID", 9, view=0, widget=0))
    add("number_variant_1", "A number with variant 1, which only dial and bar take.",
        mutate(rich, widget_field(1, 0, "variant", 1)),
        refused("VARIANT_INVALID", 9, view=1, widget=0))
    add("dial_param_1", "A dial with param 1, which only strip and gforce take.",
        mutate(rich, widget_field(0, 0, "param", 1)),
        refused("PARAM_INVALID", 9, view=0, widget=0))

    def param(value):
        def edit(model):
            wid(model, 1, 3)["param"] = value
        return edit
    add("strip_param_9", "A strip window of 9 s, below 10.",
        mutate(rich_with(strip_widget), param(9)), refused("PARAM_INVALID", 9, view=1, widget=3))
    add("strip_param_301", "A strip window of 301 s, above 300.",
        mutate(rich_with(strip_widget), param(301)),
        refused("PARAM_INVALID", 9, view=1, widget=3))
    add("gforce_param_3", "A gforce trail of 3, below 4.",
        mutate(rich_with(gforce_widget), param(3)), refused("PARAM_INVALID", 9, view=1, widget=3))
    add("gforce_param_17", "A gforce trail of 17, above 16.",
        mutate(rich_with(gforce_widget), param(17)),
        refused("PARAM_INVALID", 9, view=1, widget=3))

    def run_point(index, **values):
        def edit(model):
            points_of(model, 1, 3)[index].update(values)
        return edit
    add("reference_point_nan", "Point 20 of an xy run has y NaN.",
        mutate(rich_with(xy_widget), run_point(20, y="NaN")),
        refused("REFERENCE_RUN_INVALID", 9, view=1, widget=3))
    add("reference_x_decreasing", "Point 10's x is below point 9's.",
        mutate(rich_with(xy_widget), run_point(10, x=1000.0)),
        refused("REFERENCE_RUN_INVALID", 9, view=1, widget=3))
    add("reference_y_outside_channel_1",
        "Point 5's y is 2.5: inside channel 0's scale (0 to 8000 rpm) but outside channel 1's "
        "(-1 to 2 bar), which is the y axis.",
        mutate(rich_with(xy_widget), run_point(5, y=2.5)),
        refused("REFERENCE_RUN_INVALID", 9, view=1, widget=3))
    add("reference_x_outside_channel_0",
        "Point 0's x is -1: inside channel 1's scale but outside channel 0's, the x axis.",
        mutate(rich_with(xy_widget), run_point(0, x=-1.0)),
        refused("REFERENCE_RUN_INVALID", 9, view=1, widget=3))

    # 10. Text grammars.
    add("signal_name_upper_case",
        "Coolant_C breaks the dictionary's name grammar, so it could never resolve.",
        mutate(rich, channel_field(1, 0, 0, signal_name="Coolant_C")),
        refused("SIGNAL_NAME_INVALID", 10, view=1, widget=0, channel=0))
    add("source_unit_invalid", "A source unit with a space, outside the unit grammar.",
        mutate(rich, channel_field(1, 0, 0, source_unit="deg C")),
        refused("SOURCE_UNIT_INVALID", 10, view=1, widget=0, channel=0))
    add("label_not_ascii", "A channel label holding a degree sign, outside printable ASCII.",
        mutate(rich, channel_field(1, 0, 0, label="TEMP °C")),
        refused("LABEL_INVALID", 10, view=1, widget=0, channel=0))

    def bad_view_name(model):
        model["views"][1]["name"] = "Sta\ttus"
    add("view_name_not_ascii", "A view name holding a tab.", mutate(rich, bad_view_name),
        refused("VIEW_NAME_INVALID", 10, view=1))

    # 11. The dictionary's types and units, at install only.
    add("lamp_on_f32_signal",
        "A lamp bound to engine_rpm, an f32 signal, with source unit bool. Refused at install; "
        "at boot the channel is UNAVAILABLE.",
        mutate(rich, channel_field(1, 2, 0, signal_name="engine_rpm")),
        install_only("SIGNAL_TYPE_MISMATCH", 11, boot_accepted([(1, 2, 0)]),
                     view=1, widget=2, channel=0))
    add("dial_on_bool_signal",
        "A dial bound to mil_on, a bool signal, with source unit bool and display unit COUNT. "
        "Only a lamp takes bool.",
        mutate(rich, channel_field(0, 0, 0, signal_name="mil_on", source_unit="bool",
                                   unit="DISPLAY_UNIT_COUNT", maximum=1.0, dirty_epsilon=0.0,
                                   warn_hi=1.0, target=1.0)),
        install_only("SIGNAL_TYPE_MISMATCH", 11, boot_accepted([(0, 0, 0)]),
                     view=0, widget=0, channel=0))
    add("source_unit_differs",
        "A number whose source unit is degF on coolant_c, which the dictionary gives in degC. "
        "Refused at install; at boot the channel is UNAVAILABLE and its gain is never applied.",
        mutate(rich, channel_field(1, 0, 0, source_unit="degF")),
        install_only("SOURCE_UNIT_MISMATCH", 11, boot_accepted([(1, 0, 0)]),
                     view=1, widget=0, channel=0))
    return cases


def dictionary_cases():
    rich = fx.rich_bundle
    cases = []

    def channel_field(view, index, channel, **values):
        def edit(model):
            chan(model, view, index, channel).update(values)
        return edit

    cases.append(case(
        "unknown_signal",
        "The dual's channel 1 names oil_temp_c, which the dictionary does not hold. Accepted: "
        "that channel shows UNAVAILABLE, and the dual's channel 0 is unaffected.",
        mutate(rich, channel_field(1, 1, 1, signal_name="oil_temp_c")),
        accepted([(1, 1, 1)])))
    cases.append(case(
        "retired_signal",
        "The number names old_boost, which the dictionary retired, in kPa. Accepted: the "
        "channel shows UNAVAILABLE.",
        mutate(rich, channel_field(1, 0, 0, signal_name="old_boost", source_unit="kPa",
                                   unit="DISPLAY_UNIT_KPA", minimum=0.0, maximum=250.0,
                                   decimals=0, dirty_epsilon=1.0, warn_hi=200.0)),
        accepted([(1, 0, 0)])))
    cases.append(case(
        "source_unit_differs_on_channel_1",
        "The dual's channel 1 expects coolant_c in degF; the dictionary gives degC. Refused at "
        "install; at boot only that channel is UNAVAILABLE.",
        mutate(rich, channel_field(1, 1, 1, source_unit="degF")),
        install_only("SOURCE_UNIT_MISMATCH", 11, boot_accepted([(1, 1, 1)]),
                     view=1, widget=1, channel=1)))
    return cases


# --- The catalogue's screens ----------------------------------------------------------------
#
# A screen is the catalogue's notation for one bundle's styles and views. It names no device, so
# each is judged on the MVP board, gauge_143_co5300, in that board's own envelope: format 2, its
# id, hardware and panel, and the fixture dictionary. A screen has no follow_group and no default
# view, so they are the proto defaults: false, and view 0.

# The verdicts, by hand from docs/14's format 2 list, on the fixture with its slots 5 to 8.
# Every screen is accepted at install and at boot with no channel UNAVAILABLE: every bound is
# inside 466 x 466; every scale's widest value is at most 5 characters (-1.00, 16.0, 9000, 300);
# every threshold and origin is inside its scale, with warn_lo below warn_hi; the only origin is
# on a dial; no threshold is on a lamp or a gforce; dial variants are 0 or 1 and the strip's
# window is 30 s; the xy run's 51 points rise in x from 2000 to 7000 rpm, within channel 0's
# scale, and keep y within channel 1's -1 to 2 bar; and every signal is an active fixture slot
# whose type the kind takes and whose unit is the channel's source_unit (mil_on bool on the
# lamp, the others f32).
CATALOGUE_VERDICTS = {
    "01_big_dial.json": accepted(),
    "02_two_up.json": accepted(),
    "03_quad_split.json": accepted(),
    "04_rim_ring.json": accepted(),
    "05_history_mix.json": accepted(),
    "06_xy_pull.json": accepted(),
}

WIDGET_KINDS = ("WIDGET_KIND_UNSPECIFIED", "WIDGET_KIND_DIAL", "WIDGET_KIND_NUMBER",
                "WIDGET_KIND_BAR", "WIDGET_KIND_LAMP", "WIDGET_KIND_DUAL", "WIDGET_KIND_COLUMNS",
                "WIDGET_KIND_GFORCE", "WIDGET_KIND_STRIP", "WIDGET_KIND_XY")
SCREEN_KEYS = {"format", "panel", "styles", "views", "channel_count", "note"}
SCREEN_STYLE_KEYS = {"style_id", "palette_id", "font_id", "roles"}
SCREEN_WIDGET_KEYS = {"kind", "style", "bounds", "type_ref", "channels", "flags", "variant",
                      "param", "reference_run"}
SCREEN_CHANNEL_KEYS = {"label", "signal", "source_unit", "unit", "gain", "offset", "min", "max",
                       "decimals", "dirty_epsilon", "warn_lo", "warn_hi", "target", "origin"}
SCREEN_NUMBERS = ("gain", "offset", "min", "max", "decimals", "dirty_epsilon")
SCREEN_OPTIONALS = ("warn_lo", "warn_hi", "target", "origin")
SCREEN_FLAGS = {"show_value": fx.SHOW_VALUE, "show_label": fx.SHOW_LABEL,
                "show_peak": fx.SHOW_PEAK, "show_level_bar": fx.SHOW_LEVEL_BAR}


def read_json(path):
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)


def screen_enum(prefix, names, value, where):
    """An id in the notation as the enum value display.proto names for it."""
    name = prefix + str(value).upper()
    if name not in names:
        raise GeneratorError("{0}: {1!r} has no {2}* value".format(where, value, prefix))
    return name


def only_keys(item, allowed, where):
    """Stop on a key the conversion does not know, rather than drop it silently."""
    unknown = set(item) - allowed
    if unknown:
        raise GeneratorError("{0}: keys this generator does not convert: {1}".format(
            where, ", ".join(sorted(unknown))))


def palette_face(style_id, palette_id, where):
    """Whether a palette is a light face: its `face` in the style's source (docs/18)."""
    source = read_json(os.path.join(STYLES_DIR, style_id, "style.json"))
    for palette in source["palettes"]:
        if palette["palette_id"] == palette_id:
            if palette["face"] not in ("dark", "light"):
                raise GeneratorError("{0}: palette face {1!r}".format(where, palette["face"]))
            return palette["face"] == "light"
    raise GeneratorError("{0}: {1} has no palette {2}".format(where, style_id, palette_id))


def screen_style(item, where):
    only_keys(item, SCREEN_STYLE_KEYS, where)
    roles = item["roles"]
    names = [field[:-len("_rgb")] for field in fx.COLOR_FIELDS]
    if sorted(roles) != sorted(names):
        raise GeneratorError("{0}: roles {1}, not ColorsV2's seven".format(where, sorted(roles)))
    colors = {}
    for name in names:
        text = roles[name]
        if len(text) != 7 or text[0] != "#":
            raise GeneratorError("{0}: role {1} is {2!r}, not #RRGGBB".format(where, name, text))
        colors[name + "_rgb"] = int(text[1:], 16)
    return fx.style(screen_enum("GAUGE_STYLE_", fx.GAUGE_STYLES, item["style_id"], where),
                    screen_enum("VALUE_FONT_", fx.VALUE_FONTS, item["font_id"], where),
                    colors, palette_face(item["style_id"], item["palette_id"], where))


def screen_channel(item, kind, where):
    only_keys(item, SCREEN_CHANNEL_KEYS, where)
    if kind == "WIDGET_KIND_LAMP":
        # docs/14: a lamp channel's unit is unspecified and every numeric field is unset. The
        # notation writes that as null; a number here is a screen this generator will not guess.
        for name in ("unit",) + SCREEN_NUMBERS + SCREEN_OPTIONALS:
            if item.get(name) is not None:
                raise GeneratorError("{0}: a lamp channel with {1} set".format(where, name))
        return {"label": item.get("label", ""), "signal_name": item["signal"],
                "source_unit": item["source_unit"], "unit": "DISPLAY_UNIT_UNSPECIFIED",
                "gain": 0.0, "offset": 0.0, "minimum": 0.0, "maximum": 0.0, "decimals": 0,
                "dirty_epsilon": 0.0}
    for name in ("unit",) + SCREEN_NUMBERS:
        if item.get(name) is None:
            raise GeneratorError("{0}: {1} is unset on a {2} channel".format(where, name, kind))
    return fx.channel(item["signal"], item["source_unit"],
                      screen_enum("DISPLAY_UNIT_", fx.DISPLAY_UNITS, item["unit"], where),
                      item["min"], item["max"], item["decimals"], item["dirty_epsilon"],
                      gain=item["gain"], offset=item["offset"], label=item.get("label", ""),
                      **{name: item.get(name) for name in SCREEN_OPTIONALS})


def screen_widget(item, where):
    only_keys(item, SCREEN_WIDGET_KEYS, where)
    kind = screen_enum("WIDGET_KIND_", WIDGET_KINDS, item["kind"], where)
    x, y, width, height = item["bounds"]
    flags = 0
    for name in item.get("flags", []):
        if name not in SCREEN_FLAGS:
            raise GeneratorError("{0}: flag {1!r} is not a WidgetFlag".format(where, name))
        flags |= SCREEN_FLAGS[name]
    channels = [screen_channel(entry, kind, "{0}.channels[{1}]".format(where, index))
                for index, entry in enumerate(item["channels"])]
    points = [fx.point(x_value, y_value) for x_value, y_value in item.get("reference_run", [])]
    return fx.widget(kind, item["style"], x, y, width, height, channels,
                     variant=item.get("variant", 0), flags=flags, param=item.get("param", 0),
                     reference_points=points)


def screen_model(screen, where, device="gauge_143_co5300"):
    """A catalogue screen as a DisplayBundleV2 model, in `device`'s envelope."""
    only_keys(screen, SCREEN_KEYS, where)
    if screen["format"] != 2:
        raise GeneratorError("{0}: format {1}".format(where, screen["format"]))
    panel = fx.DEVICES[device]["panel"]
    if [screen["panel"]["width"], screen["panel"]["height"]] != fx.PANEL_EXTENTS[panel]:
        raise GeneratorError("{0}: a panel of {1}, not {2}'s".format(where, screen["panel"], panel))
    bundle = fx.envelope(device)
    bundle["styles"] = [screen_style(item, "{0}.styles[{1}]".format(where, index))
                        for index, item in enumerate(screen["styles"])]
    for view_index, item in enumerate(screen["views"]):
        widgets = [screen_widget(entry, "{0}.views[{1}].widgets[{2}]".format(
            where, view_index, index)) for index, entry in enumerate(item["widgets"])]
        bundle["views"].append(fx.view(item["name"], widgets))
    channels = sum(len(view["channels"]) for view in bundle["views"])
    if channels != screen["channel_count"]:
        raise GeneratorError("{0}: {1} channels, and the screen says {2}".format(
            where, channels, screen["channel_count"]))
    return bundle


def catalogue_cases():
    files = sorted(name for name in os.listdir(SCREENS_DIR) if name.endswith(".json"))
    if files != sorted(CATALOGUE_VERDICTS):
        raise GeneratorError("the {0} screens are {1}, and CATALOGUE_VERDICTS judges {2}: write "
                             "a verdict by hand for each".format(
                                 CATALOGUE_STYLE, files, sorted(CATALOGUE_VERDICTS)))
    cases = []
    for name in files:
        path = os.path.join(SCREENS_DIR, name)
        relative = os.path.relpath(path, REPO_ROOT).replace(os.sep, "/")
        screen = read_json(path)
        stem = name[:-len(".json")]
        cases.append(case(
            "catalogue_{0}_{1}".format(CATALOGUE_STYLE, stem),
            "The catalogue's {0} screen {1}, on the MVP board. {2}".format(
                CATALOGUE_STYLE, stem, screen["note"]),
            screen_model(screen, relative), CATALOGUE_VERDICTS[name],
            extra={"catalogue_screen": relative}))
    return cases


def build():
    return {
        "spec": "OBDuck display bundle format 2: wire-format class 17",
        "source": "D-100, D-105; docs/14-wire-format.md section Display bundle format 2 - frozen; "
                  "docs/17-mvp-usb-protocol.md section Object transfer and layout install; "
                  "schema/display.proto and display.options.",
        "generated_by": "tools/vectors/gen_display_v2_vectors.py. Do not edit by hand: change "
                        "the generator and run it. make schema-test fails while this file is "
                        "stale.",
        "note": "Every hex is protoc --encode of the protoc_text beside it, against "
                "protoc_message where a case names one and obduck.display.DisplayBundleV2 "
                "otherwise, except where payload_note says how the bytes were built from protoc "
                "output. Reproduce one with: protoc --proto_path=schema "
                "--encode=obduck.display.DisplayBundleV2 schema/display.proto < <protoc_text>. "
                "sha256_hex is the SHA-256 of hex. A model uses proto field names, bytes as "
                "<field>_hex, enums by name or by number when display.proto has no name for "
                "the value, floats as the binary32 value encoded, and the strings NaN, Infinity "
                "and -Infinity for non-finite floats. An absent submessage key is an absent "
                "submessage; an optional float key is present exactly when the field is on the "
                "wire. A view's channels and reference_points are its flat lists, in widget "
                "order.",
        "how_to_run": {
            "stages": "install: a CommitObjectTransfer of hex on the case's fixture device, "
                      "whose panel identified as its `panel` and whose provisioned dictionary is "
                      "fixture.dictionary. boot: the same device choosing hex from a display "
                      "slot. Boot applies steps 1 to 3 without the panel check and steps 5 to "
                      "10 of docs/14's format 2 list; steps 4 and 11 are install only.",
            "encode": "The Console encoder produces exactly hex from model. The firmware "
                      "decoder decodes hex to model, and both stages accept it.",
            "catalogue_screen": "An encode case that names a catalogue_screen is that example "
                                "screen, converted to model by the generator from docs/14: its "
                                "style and font ids as GaugeStyle and ValueFont, its roles as "
                                "the seven colours, its palette's face as light_face, each "
                                "widget's flags as WidgetFlag bits and an absent variant or "
                                "param as 0, each channel's unit as DisplayUnit and its numbers "
                                "as binary32, a lamp channel with every numeric field unset, and "
                                "each reference run as the view's points. type_ref has no field. "
                                "The Console compiles the screen to exactly hex.",
            "decode_only": "Decoders decode hex to model, and both stages accept it. No encoder "
                           "is asked to produce these bytes.",
            "refused": "The firmware reports `rule` as the first rule broken, from list step "
                       "`step`, with exactly the indices listed, and at install the commit "
                       "answers `commit` with a human_detail that begins with `rule`. The "
                       "Console's validator raises `rule` among its issues.",
            "dictionary": "Judged as refused cases at install where install is refused. At "
                          "boot the bundle is accepted and the listed channels show "
                          "UNAVAILABLE, resolved by name against the fixture dictionary.",
            "indices": "view is the index in views; widget the index in that view's widgets; "
                       "channel the index among that widget's channels (0 to channel_count - "
                       "1), not in the view's flat list; style the index in styles.",
            "unavailable_channels": "[view, widget, channel] triples that resolve to "
                                    "UNAVAILABLE at boot against the fixture dictionary: an "
                                    "unknown or retired name, or a known signal of the wrong "
                                    "type or unit.",
        },
        "fixture": {
            "dictionary": {
                "canonical_text": fx.FIXTURE_DICTIONARY,
                "sha256_hex": fx.FIXTURE_SHA256,
                "note": "Written in the generator, never read from signals.yaml. engine_rpm f32 "
                        "rpm, coolant_c f32 degC, map_kpa f32 kPa, mil_on bool, old_boost "
                        "retired, then, for the catalogue's screens, vehicle_speed f32 kph, "
                        "throttle_pct f32 pct, intake_air_c f32 degC and "
                        "control_module_voltage_v f32 V.",
            },
            "other_dictionary_sha256_hex": fx.OTHER_SHA256,
            "devices": fx.DEVICES,
            "image": fx.IMAGE,
            "stranger_device_id_hex": fx.STRANGER_DEVICE_ID_HEX,
            "panel_extents": fx.PANEL_EXTENTS,
            "max_encoded_bytes": MAX_ENCODED_BYTES,
        },
        "encode": encode_cases() + catalogue_cases(),
        "decode_only": decode_only_cases(),
        "refused": refused_cases(),
        "dictionary": dictionary_cases(),
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--check", action="store_true",
                        help="fail if the committed file differs from what this writes")
    arguments = parser.parse_args(argv)
    try:
        return write_or_check(OUT, build(), arguments.check)
    except GeneratorError as error:
        sys.stderr.write("gen_display_v2_vectors: {0}\n".format(error))
        return EXIT_FAILED


if __name__ == "__main__":
    sys.exit(main())
