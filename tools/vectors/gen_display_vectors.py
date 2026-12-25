#!/usr/bin/env python3
"""Write schema/testvectors/display_bundle_v1.json, wire-format class 14 (D-094).

    python3 tools/vectors/gen_display_vectors.py            write the vector file
    python3 tools/vectors/gen_display_vectors.py --check    fail if the committed file is stale

Every case is a bundle model, its protoc text and the bytes `protoc --encode` makes of that
text, judged at the two stages D-094 names: `install`, a CommitObjectTransfer on the named
fixture Gauge, and `boot`, the Gauge choosing a stored bundle. The verdicts are written below by
hand from docs/14-wire-format.md section "Display bundle format 1 - frozen", never computed by a
codec; tools/tests/test_display_vector.py replays every one through a decoder and validator of
its own, written from the same section.

Only `schema/testvectors/display_layout_ir_v1.json` is read: the console_golden case is that
layout with a fixed envelope, which ties the Console's IR golden to the wire.
"""

import argparse
import hashlib
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import display_fixture as fx  # noqa: E402
from vector_common import (  # noqa: E402
    EXIT_FAILED, GeneratorError, VECTORS_DIR, f32, f32_bits, length_delimited,
    protoc_encode, varint, write_or_check)

OUT = os.path.join(VECTORS_DIR, "display_bundle_v1.json")
IR_GOLDEN = os.path.join(VECTORS_DIR, "display_layout_ir_v1.json")
MESSAGE = "obduck.display.DisplayBundle"
PROTO = "display.proto"
MAX_ENCODED_BYTES = 9414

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

IR_KINDS = {"dial": "WIDGET_KIND_DIAL", "number": "WIDGET_KIND_NUMBER",
            "bar": "WIDGET_KIND_BAR", "lamp": "WIDGET_KIND_LAMP"}
IR_PROFILES = {
    "waveshare-s3-touch-amoled-1.43-sh8601": "DISPLAY_PROFILE_WAVESHARE_143_SH8601",
    "waveshare-s3-touch-amoled-1.43-co5300": "DISPLAY_PROFILE_WAVESHARE_143_CO5300",
    "waveshare-s3-touch-amoled-1.64-co5300-v1": "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1",
    "waveshare-s3-touch-amoled-1.64-co5300-v2": "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2",
}


# --- Verdicts ------------------------------------------------------------------------------

def accepted(unavailable=(), dictionary_current=True):
    return {
        "install": {"accepted": True},
        "boot": {"accepted": True, "dictionary_current": dictionary_current,
                 "unavailable_widgets": [list(pair) for pair in unavailable]},
    }


def refusal(rule, **indices):
    status, detail = COMMIT_FOR_RULE.get(rule, ("INVALID_ARGUMENT", "BUNDLE_CONTENT_INVALID"))
    return {"accepted": False, "rule": rule, "indices": dict(indices),
            "commit": {"status": STATUS[status], "status_name": status,
                       "detail_code": DETAIL[detail], "detail_name": detail}}


def refused(rule, **indices):
    """Refused at install and at boot, by the same first rule."""
    install = refusal(rule, **indices)
    boot = {key: value for key, value in install.items() if key != "commit"}
    return {"install": install, "boot": boot}


def install_only(rule, boot, **indices):
    return {"install": refusal(rule, **indices), "boot": boot}


# --- Cases ---------------------------------------------------------------------------------

def encoded(model):
    text = fx.to_protoc_text(model)
    return text, protoc_encode(MESSAGE, PROTO, text)


def case(name, description, model, verdicts, device="gauge_143_co5300", console_issue=None,
         console_document=None, data=None, payload_note=None, include_model=True, extra=None):
    text, data_from_text = encoded(model)
    body = data if data is not None else data_from_text
    entry = {"name": name, "description": description, "device": device}
    if include_model:
        entry["model"] = model
    entry["protoc_text"] = text
    if payload_note is not None:
        entry["payload_note"] = payload_note
    entry["hex"] = body.hex()
    entry["encoded_size"] = len(body)
    entry["sha256_hex"] = hashlib.sha256(body).hexdigest()
    entry["verdicts"] = verdicts
    if "install" in verdicts and not verdicts["install"]["accepted"]:
        entry["console_issue"] = console_issue
        if console_document is not None:
            entry["console_document"] = console_document
    if extra:
        entry.update(extra)
    return entry


def console_golden():
    with open(IR_GOLDEN, "r", encoding="utf-8") as handle:
        ir = json.load(handle)
    profile = IR_PROFILES[ir["display_profile_id"]]
    device = [name for name, item in sorted(fx.DEVICES.items()) if item["panel"] == profile][0]
    bundle = fx.envelope(device, profile)
    bundle["follow_group"] = ir["follow_group"]
    bundle["default_view_index"] = ir["default_view_index"]
    bundle["styles"] = [fx.style(IR_KINDS[item["kind"]], item["colors"]) for item in ir["styles"]]
    for view in ir["views"]:
        widgets = []
        for item in view["widgets"]:
            scale, bounds = item["scale"], item["bounds"]
            widgets.append(fx.widget(
                IR_KINDS[item["kind"]], item["style_index"], item["label"],
                item["signal"]["signal_name"], item["signal"]["expected_unit"],
                scale["minimum"], scale["maximum"], scale["decimals"], scale["dirty_epsilon"],
                bounds["x"], bounds["y"], bounds["width"], bounds["height"]))
        bundle["views"].append({"name": view["name"], "widgets": widgets})
    return device, bundle


def maximal():
    kinds = ("WIDGET_KIND_DIAL", "WIDGET_KIND_NUMBER", "WIDGET_KIND_BAR", "WIDGET_KIND_LAMP")
    white = {name: 0xFFFFFF for name in fx.COLOR_FIELDS}
    bundle = fx.envelope("gauge_143_co5300")
    bundle["follow_group"] = True
    bundle["default_view_index"] = 7
    bundle["styles"] = [fx.style(kinds[index % 4], white) for index in range(16)]
    for view_index in range(8):
        widgets = []
        for widget_index in range(8):
            kind_index = widget_index % 4
            style_index = kind_index + 4 * ((view_index + widget_index // 4) % 4)
            name = "v{0}w{1}_".format(view_index, widget_index).ljust(39, "x")
            label = "L{0}{1} ~!#$%&*+-/=".format(view_index, widget_index)
            widgets.append(fx.widget(
                kinds[kind_index], style_index, label, name, "Unit_abcdef",
                -1.0e30, 1.0e30, 6, 0.125, 200 + widget_index, 200 + view_index, 200, 200))
        bundle["views"].append({"name": "View {0} ".format(view_index).ljust(23, "."),
                                "widgets": widgets})
    return bundle


def encode_cases():
    cases = []
    cases.append(case(
        "minimal", "One view, one number widget, one style.",
        fx.minimal_bundle(), accepted()))

    device, golden = console_golden()
    cases.append(case(
        "console_golden",
        "display_layout_ir_v1.json's layout with a fixed envelope: the IR golden on the wire. "
        "It targets the SH8601 panel the IR names.",
        golden, accepted(), device=device))

    portrait = fx.envelope("gauge_164_v1")
    portrait["styles"] = [fx.style("WIDGET_KIND_BAR")]
    portrait["views"] = [{"name": "Portrait", "widgets": [fx.widget(
        "WIDGET_KIND_BAR", 0, "COOLANT", "coolant_c", "degC", -40.0, 160.0, 0, 1.0,
        200, 400, 80, 56)]}]
    cases.append(case(
        "portrait_edge",
        "The 1.64 V1 profile; a bar widget whose rectangle ends exactly at 280 x 456.",
        portrait, accepted(), device="gauge_164_v1"))

    big = maximal()
    cases.append(case(
        "maximal",
        "8 views of 8 widgets, 16 styles, colours 0xFFFFFF, every name, unit, label and view "
        "name at its limit. Its signals are unknown to the fixture, so it installs and every "
        "widget shows UNAVAILABLE.",
        big, accepted(unavailable=[(v, w) for v in range(8) for w in range(8)]),
        extra={"max_encoded_bytes": MAX_ENCODED_BYTES,
               "max_note": "obduck_display_DisplayBundle_size in display.pb.h. The hardware "
                           "string is the device's own, 20 bytes of its 32, and the integers "
                           "are not at their widest varints, so this is below the bound."}))

    rounding = fx.minimal_bundle()
    rounding["views"][0]["widgets"][0]["scale"].update(
        {"minimum": f32(0.1), "maximum": f32(100.5), "dirty_epsilon": f32(0.05)})
    cases.append(case(
        "float_rounding",
        "minimum 0.1 is binary32 bits 3dcccccd and dirty_epsilon 0.05 is 3d4ccccd. An encoder "
        "writes the binary32 nearest the authored value (Math.fround).",
        rounding, accepted(),
        extra={"authored": {"minimum": 0.1, "maximum": 100.5, "dirty_epsilon": 0.05},
               "float_bits": {"minimum": f32_bits(0.1), "maximum": f32_bits(100.5),
                              "dirty_epsilon": f32_bits(0.05)}}))

    black = fx.minimal_bundle()
    black["styles"] = [fx.style("WIDGET_KIND_NUMBER", {name: 0 for name in fx.COLOR_FIELDS})]
    black["views"][0]["widgets"][0]["scale"].update({"minimum": f32(-40.0), "maximum": 0.0})
    cases.append(case(
        "all_black_style",
        "A style whose every colour is 0, sent as an empty colors submessage, and a scale whose "
        "maximum is 0 and so absent on the wire. A decoder that starts from the C++ defaults "
        "(white foreground, range_max 100) decodes the wrong model.",
        black, accepted()))

    follow = fx.rich_bundle()
    follow["follow_group"] = True
    follow["default_view_index"] = 1
    cases.append(case(
        "follow_group_and_last_default_view",
        "follow_group set, and the default view is the last one.",
        follow, accepted()))
    return cases


def decode_only_cases():
    cases = []
    base = fx.minimal_bundle()
    _, base_data = encoded(base)

    # An unknown top-level field 100 (varint 1), and an unknown field 15 (varint 7) inside the
    # widget. The widget is rebuilt around its protoc encoding, so the view and the bundle are
    # re-framed by hand.
    view = base["views"][0]
    _, head = encoded(dict(base, views=[]))
    name_only = protoc_encode("obduck.display.View", PROTO,
                              'name: "{0}"\n'.format(view["name"]))
    widget_bytes = protoc_encode("obduck.display.Widget", PROTO,
                                 fx.widget_body_text(view["widgets"][0]) + "\n")
    # The hand framing reproduces protoc's own when nothing is added.
    if head + length_delimited(9, name_only + length_delimited(2, widget_bytes)) != base_data:
        raise GeneratorError("unknown_field_ignored: the hand framing disagrees with protoc")
    widget_with_unknown = widget_bytes + varint((15 << 3) | 0) + varint(7)
    rebuilt_view = name_only + length_delimited(2, widget_with_unknown)
    data = head + length_delimited(9, rebuilt_view) + varint((100 << 3) | 0) + varint(1)
    cases.append(case(
        "unknown_field_ignored",
        "minimal plus an unknown top-level field and an unknown widget field. A decoder skips "
        "both: within format 1 an unknown field is ignored, which is why a field that changes "
        "what is drawn starts a new format.",
        base, accepted(), data=data,
        payload_note="protoc_text is the model. hex is protoc's encoding of the bundle without "
                     "views, then field 9 framed by hand around protoc's View name and its "
                     "Widget with field 15 = 7 (78 07) appended, then field 100 = 1 (a0 06 01)."))

    negative = fx.minimal_bundle()
    negative["views"][0]["widgets"][0]["scale"]["minimum"] = -0.0
    cases.append(case(
        "negative_zero_minimum",
        "minimum is -0.0, which protoc writes and an encoder that omits defaults does not. A "
        "decoder accepts it: -0.0 is finite and below the maximum. No encode case holds -0.0.",
        negative, accepted()))

    # The same fields as minimal, the top-level fields in reverse order.
    pieces = []
    for key in ("views", "styles", "default_view_index", "follow_group",
                "dictionary_sha256_hex", "display_profile", "target_hardware",
                "target_device_id_hex", "format_version"):
        part = {k: v for k, v in base.items() if k == key}
        if key in ("views", "styles"):
            for item in base[key]:
                pieces.append(encoded({key: [item]})[1])
        elif part:
            pieces.append(encoded(part)[1])
    data = b"".join(pieces)
    cases.append(case(
        "fields_out_of_order",
        "minimal with its top-level fields in reverse field order. It decodes to the same "
        "model, and its SHA-256 differs from minimal's: the hash covers the bytes as sent.",
        base, accepted(), data=data,
        payload_note="The concatenation of protoc's encodings of single-field bundles, from "
                     "field 9 down to field 1.",
        extra={"same_model_as": "minimal", "sha256_differs_from": hashlib.sha256(base_data).hexdigest()}))
    return cases


def mutate(builder, edit):
    model = builder()
    edit(model)
    return model


def w(model, view, index):
    return model["views"][view]["widgets"][index]


def refused_cases():
    rich = fx.rich_bundle
    cases = []

    def add(name, description, model, verdicts, **keywords):
        cases.append(case(name, description, model, verdicts, **keywords))

    # 1. Decoding.
    _, minimal_data = encoded(fx.minimal_bundle())
    add("truncated", "minimal without its last byte.", fx.minimal_bundle(),
        refused("DECODE_FAILED"), data=minimal_data[:-1], include_model=False,
        payload_note="protoc's encoding of protoc_text with the last byte removed.")
    assert minimal_data[:2] == bytes.fromhex("0801")
    add("wrong_wire_type",
        "format_version (field 1, varint) sent as a length-delimited field.",
        fx.minimal_bundle(), refused("DECODE_FAILED"),
        data=bytes.fromhex("0a0101") + minimal_data[2:], include_model=False,
        payload_note="protoc's encoding of protoc_text with its first field, 08 01, replaced "
                     "by 0a 01 01.")

    def nine_views(model):
        model["views"] = [{"name": "View {0}".format(index), "widgets": []} for index in range(9)]
    add("nine_views", "9 views, one over the bound.", mutate(rich, nine_views),
        refused("DECODE_FAILED"), console_issue="VIEW_LIMIT_EXCEEDED")

    def nine_widgets(model):
        model["views"][1]["widgets"] = [dict(w(model, 1, 0)) for _ in range(9)]
    add("nine_widgets", "9 widgets in one view, one over the bound.", mutate(rich, nine_widgets),
        refused("DECODE_FAILED"), console_issue="WIDGET_LIMIT_EXCEEDED")

    def seventeen_styles(model):
        # D-067 counts only used, semantically distinct styles against the bound, so each of
        # the 14 added bar styles has its own background and is drawn by its own bar widget:
        # the document form is 17 used, distinct styles, which the Console refuses too.
        for index in range(14):
            colors = dict(fx.PALETTE)
            colors["background_rgb"] = index + 1
            model["styles"].append(fx.style("WIDGET_KIND_BAR", colors))
        for view in range(2):
            widgets = []
            for slot in range(7):
                style_index = 3 + view * 7 + slot
                widgets.append(fx.widget(
                    "WIDGET_KIND_BAR", style_index, "BAR {0}".format(style_index),
                    "engine_rpm", "rpm", 0.0, 8000.0, 0, 25.0, 33 + slot * 57, 183, 50, 100))
            model["views"].append({"name": "Bars {0}".format(view + 1), "widgets": widgets})
    add("seventeen_styles", "17 used, distinct styles, one over the bound.",
        mutate(rich, seventeen_styles), refused("DECODE_FAILED"),
        console_issue="STYLE_LIMIT_EXCEEDED")

    def long_signal(model):
        w(model, 1, 0)["signal"]["signal_name"] = "c" * 40
    add("signal_name_40_bytes", "A 40-byte signal name, one over the bound.",
        mutate(rich, long_signal), refused("DECODE_FAILED"),
        console_issue="SIGNAL_NAME_TOO_LONG")

    # 2. Format.
    def format_zero(model):
        model["format_version"] = 0
    add("format_0", "format_version absent, so 0.", mutate(rich, format_zero),
        refused("FORMAT_UNSUPPORTED"))

    def format_two(model):
        model["format_version"] = 2
    add("format_2", "format_version 2, which no format-1 Gauge supports.",
        mutate(rich, format_two), refused("FORMAT_UNSUPPORTED"))

    # 3. Identity and target.
    def short_id(model):
        model["target_device_id_hex"] = model["target_device_id_hex"][:30]
    add("device_id_15_bytes", "A 15-byte target_device_id.", mutate(rich, short_id),
        refused("ID_INVALID"))

    def short_dictionary(model):
        model["dictionary_sha256_hex"] = model["dictionary_sha256_hex"][:62]
    add("dictionary_sha256_31_bytes", "A 31-byte dictionary_sha256.",
        mutate(rich, short_dictionary), refused("ID_INVALID"))

    def other_device(model):
        model["target_device_id_hex"] = fx.STRANGER_DEVICE_ID_HEX
    add("another_device", "A bundle for another Gauge.", mutate(rich, other_device),
        refused("DEVICE_MISMATCH"))

    def other_hardware(model):
        model["target_hardware"] = fx.HARDWARE_164
    add("another_hardware", "Another board's hardware string.", mutate(rich, other_hardware),
        refused("HARDWARE_MISMATCH"))

    def profile_zero(model):
        model["display_profile"] = "DISPLAY_PROFILE_UNSPECIFIED"
    add("display_profile_0", "display_profile absent, so UNSPECIFIED.",
        mutate(rich, profile_zero), refused("PROFILE_UNKNOWN"))

    def profile_unknown(model):
        model["display_profile"] = 99
    add("display_profile_99", "A display profile value no format-1 Gauge knows.",
        mutate(rich, profile_unknown), refused("PROFILE_UNKNOWN"))

    def other_panel(model):
        model["display_profile"] = "DISPLAY_PROFILE_WAVESHARE_143_SH8601"
    add("another_panel",
        "A bundle compiled for the SH8601 panel, on the CO5300 Gauge. Refused at install; at "
        "boot the panel is not checked again, so a stored copy is used.",
        mutate(rich, other_panel),
        install_only("DISPLAY_PROFILE_MISMATCH",
                     {"accepted": True, "dictionary_current": True, "unavailable_widgets": []}))

    def other_dictionary(model):
        model["dictionary_sha256_hex"] = fx.OTHER_SHA256
    add("another_dictionary",
        "A bundle compiled against another dictionary. Refused at install; at boot it is kept "
        "and resolved by name, and GetObjectStatus reports dictionary_current false.",
        mutate(rich, other_dictionary),
        install_only("DICTIONARY_MISMATCH",
                     {"accepted": True, "dictionary_current": False, "unavailable_widgets": []}))

    # 5. Required submessages.
    def drop(view, index, key):
        def edit(model):
            del w(model, view, index)[key]
        return edit
    add("missing_signal", "A widget with no signal.", mutate(rich, drop(1, 1, "signal")),
        refused("FIELD_MISSING", view=1, widget=1))
    add("missing_scale", "A widget with no scale.", mutate(rich, drop(1, 1, "scale")),
        refused("FIELD_MISSING", view=1, widget=1))
    add("missing_bounds", "A widget with no bounds.", mutate(rich, drop(1, 1, "bounds")),
        refused("FIELD_MISSING", view=1, widget=1))

    def no_colors(model):
        del model["styles"][1]["colors"]
    add("missing_colors", "A style with no colors submessage.", mutate(rich, no_colors),
        refused("FIELD_MISSING", style=1))

    # 6 and 7. Ranges and the layout rules.
    def no_views(model):
        model["views"] = []
    add("no_views", "A bundle with no view.", mutate(rich, no_views),
        refused("VIEW_REQUIRED"), console_issue="VIEW_REQUIRED")

    def default_view(model):
        model["default_view_index"] = 2
    add("default_view_out_of_range", "default_view_index 2 with two views.",
        mutate(rich, default_view), refused("DEFAULT_VIEW_OUT_OF_RANGE"),
        console_issue="DEFAULT_VIEW_UNKNOWN")

    def empty_view_name(model):
        model["views"][1]["name"] = ""
    add("view_name_empty", "A view with no name.", mutate(rich, empty_view_name),
        refused("VIEW_NAME_REQUIRED", view=1), console_issue="NAME_REQUIRED")

    def widget_kind(value):
        def edit(model):
            w(model, 1, 1)["kind"] = value
        return edit
    add("widget_kind_0", "A widget whose kind is absent, so UNSPECIFIED.",
        mutate(rich, widget_kind("WIDGET_KIND_UNSPECIFIED")),
        refused("WIDGET_KIND_INVALID", view=1, widget=1))
    add("widget_kind_9", "A widget kind no format-1 Gauge knows.",
        mutate(rich, widget_kind(9)), refused("WIDGET_KIND_INVALID", view=1, widget=1))

    def style_kind_zero(model):
        model["styles"][2]["kind"] = "WIDGET_KIND_UNSPECIFIED"
    add("style_kind_0", "A style whose kind is absent, so UNSPECIFIED.",
        mutate(rich, style_kind_zero), refused("STYLE_KIND_INVALID", style=2))

    def wide_color(model):
        model["styles"][1]["colors"]["accent_rgb"] = 0x1000000
    add("color_above_24_bits", "A colour of 0x1000000.", mutate(rich, wide_color),
        refused("STYLE_COLOR_INVALID", style=1), console_issue="COLOR_INVALID")

    def style_reference(value):
        def edit(model):
            w(model, 1, 1)["style_index"] = value
        return edit
    add("style_index_out_of_range", "style_index 3 with three styles.",
        mutate(rich, style_reference(3)),
        refused("STYLE_REFERENCE_OUT_OF_RANGE", view=1, widget=1, style=3),
        console_issue="STYLE_UNKNOWN")
    add("style_index_256",
        "style_index 256, which does not fit the model's index; refused before narrowing.",
        mutate(rich, style_reference(256)),
        refused("STYLE_REFERENCE_OUT_OF_RANGE", view=1, widget=1),
        console_issue="STYLE_UNKNOWN")
    add("style_kind_mismatch", "A lamp widget that references the number style.",
        mutate(rich, style_reference(1)),
        refused("STYLE_KIND_MISMATCH", view=1, widget=1, style=1),
        console_issue="STYLE_KIND_MISMATCH")

    def signal_name(value):
        def edit(model):
            w(model, 1, 0)["signal"]["signal_name"] = value
        return edit
    add("signal_name_empty", "A signal binding with no name.", mutate(rich, signal_name("")),
        refused("SIGNAL_NAME_REQUIRED", view=1, widget=0), console_issue="SIGNAL_NAME_REQUIRED")
    add("signal_name_upper_case",
        "Coolant_C breaks the dictionary's name grammar, so it could never resolve.",
        mutate(rich, signal_name("Coolant_C")),
        refused("SIGNAL_NAME_INVALID", view=1, widget=0), console_issue="SIGNAL_NAME_INVALID")

    def bad_unit(model):
        w(model, 1, 0)["signal"]["expected_unit"] = "deg C"
    add("expected_unit_invalid", "An expected unit with a space, outside the unit grammar.",
        mutate(rich, bad_unit), refused("EXPECTED_UNIT_INVALID", view=1, widget=0),
        console_issue="EXPECTED_UNIT_INVALID")

    def bad_label(model):
        w(model, 1, 0)["label"] = "TEMP °C"
    add("label_not_ascii", "A label holding a degree sign, outside printable ASCII.",
        mutate(rich, bad_label), refused("LABEL_INVALID", view=1, widget=0),
        console_issue="LABEL_INVALID")

    def bad_view_name(model):
        model["views"][1]["name"] = "Sta\ttus"
    add("view_name_not_ascii", "A view name holding a tab.", mutate(rich, bad_view_name),
        refused("VIEW_NAME_INVALID", view=1), console_issue="VIEW_NAME_INVALID")

    def scale(**values):
        def edit(model):
            w(model, 1, 0)["scale"].update(values)
        return edit
    add("minimum_nan", "minimum NaN.", mutate(rich, scale(minimum="NaN")),
        refused("SCALE_INVALID", view=1, widget=0), console_issue="SCALE_INVALID")
    add("maximum_infinite",
        "maximum 1e39, which rounds to binary32 infinity. A Console that validates the double "
        "accepts it; one that validates Math.fround(1e39) does not.",
        mutate(rich, scale(maximum="Infinity")), refused("SCALE_INVALID", view=1, widget=0),
        console_issue="SCALE_INVALID", console_document={"scale": {"maximum": 1e39}})
    add("minimum_equal_maximum",
        "minimum 1.00000001 and maximum 1.00000002 both round to binary32 1.0.",
        mutate(rich, scale(minimum=1.0, maximum=1.0)), refused("SCALE_INVALID", view=1, widget=0),
        console_issue="SCALE_INVALID",
        console_document={"scale": {"minimum": 1.00000001, "maximum": 1.00000002}})
    add("minimum_above_maximum", "minimum 200 above maximum 160.",
        mutate(rich, scale(minimum=200.0)), refused("SCALE_INVALID", view=1, widget=0),
        console_issue="SCALE_INVALID")
    add("decimals_7", "decimals 7.", mutate(rich, scale(decimals=7)),
        refused("DECIMALS_INVALID", view=1, widget=0), console_issue="DECIMALS_INVALID")
    add("decimals_256", "decimals 256, which does not fit the model; refused before narrowing.",
        mutate(rich, scale(decimals=256)), refused("DECIMALS_INVALID", view=1, widget=0),
        console_issue="DECIMALS_INVALID")
    add("epsilon_negative", "dirty_epsilon -1.", mutate(rich, scale(dirty_epsilon=-1.0)),
        refused("DIRTY_EPSILON_INVALID", view=1, widget=0),
        console_issue="DIRTY_EPSILON_INVALID")
    add("epsilon_nan", "dirty_epsilon NaN.", mutate(rich, scale(dirty_epsilon="NaN")),
        refused("DIRTY_EPSILON_INVALID", view=1, widget=0),
        console_issue="DIRTY_EPSILON_INVALID")

    def bounds(**values):
        def edit(model):
            w(model, 1, 0)["bounds"].update(values)
        return edit
    add("width_0", "A widget of width 0.", mutate(rich, bounds(width=0)),
        refused("BOUNDS_INVALID", view=1, widget=0), console_issue="BOUNDS_INVALID")
    add("x_32768",
        "x 32768, which does not fit the model's int16; refused before narrowing, so "
        "BOUNDS_INVALID rather than BOUNDS_OUTSIDE_PANEL.",
        mutate(rich, bounds(x=32768)), refused("BOUNDS_INVALID", view=1, widget=0),
        console_issue="BOUNDS_OUTSIDE_PANEL")
    add("right_edge_467", "A rectangle whose right edge is 467 on a 466-pixel panel.",
        mutate(rich, bounds(x=67)), refused("BOUNDS_OUTSIDE_PANEL", view=1, widget=0),
        console_issue="BOUNDS_OUTSIDE_PANEL")
    return cases


def dictionary_cases():
    rich = fx.rich_bundle
    cases = []

    def lamp_on_f32(model):
        w(model, 1, 1)["signal"]["signal_name"] = "engine_rpm"
    cases.append(case(
        "lamp_on_f32_signal",
        "A lamp bound to engine_rpm, an f32 signal. Refused at install; at boot the widget "
        "shows UNAVAILABLE.",
        mutate(rich, lamp_on_f32),
        install_only("SIGNAL_TYPE_MISMATCH",
                     {"accepted": True, "dictionary_current": True,
                      "unavailable_widgets": [[1, 1]]}, view=1, widget=1),
        console_issue="SIGNAL_TYPE_MISMATCH"))

    def unit_mismatch(model):
        w(model, 1, 0)["signal"]["expected_unit"] = "degF"
    cases.append(case(
        "expected_unit_differs",
        "A widget expecting degF on coolant_c, which the dictionary gives in degC.",
        mutate(rich, unit_mismatch),
        install_only("EXPECTED_UNIT_MISMATCH",
                     {"accepted": True, "dictionary_current": True,
                      "unavailable_widgets": [[1, 0]]}, view=1, widget=0),
        console_issue="EXPECTED_UNIT_MISMATCH"))

    def unknown(model):
        w(model, 1, 0)["signal"]["signal_name"] = "oil_temp_c"
    cases.append(case(
        "unknown_signal",
        "A signal the dictionary does not hold. Accepted: it degrades one widget.",
        mutate(rich, unknown), accepted(unavailable=[(1, 0)])))

    def retired(model):
        w(model, 1, 0)["signal"]["signal_name"] = "old_boost"
        w(model, 1, 0)["signal"]["expected_unit"] = "kPa"
    cases.append(case(
        "retired_signal",
        "A signal the dictionary retired. Accepted: it degrades one widget.",
        mutate(rich, retired), accepted(unavailable=[(1, 0)])))
    return cases


def build():
    return {
        "spec": "OBDuck display bundle format 1: wire-format class 14",
        "source": "D-094; docs/14-wire-format.md section Display bundle format 1 - frozen; "
                  "docs/17-mvp-usb-protocol.md section Object transfer and layout install; "
                  "schema/display.proto and display.options; D-067; D-071.",
        "generated_by": "tools/vectors/gen_display_vectors.py. Do not edit by hand: change the "
                        "generator and run it. make schema-test fails while this file is stale.",
        "note": "Every hex is protoc --encode of the protoc_text beside it, except where "
                "payload_note says how the bytes were built from protoc output. Reproduce one "
                "with: protoc --proto_path=schema --encode=obduck.display.DisplayBundle "
                "schema/display.proto < <protoc_text>. sha256_hex is the SHA-256 of hex. A "
                "model uses proto field names, bytes as <field>_hex, enums by name or by number "
                "when unknown, floats as the binary32 value encoded, and the strings NaN, "
                "Infinity and -Infinity for non-finite floats. An absent submessage key is an "
                "absent submessage.",
        "how_to_run": {
            "stages": "install: a CommitObjectTransfer of hex on the case's fixture device, "
                      "whose panel identified as its `panel` and whose provisioned dictionary is "
                      "fixture.dictionary. boot: the same device choosing hex from a display "
                      "slot. Boot applies the checks of steps 1 to 3 and 5 to 8 of D-094's "
                      "ordered list, without the panel check; steps 4 and 9 are install only.",
            "encode": "The Console encoder produces exactly hex from model. The firmware "
                      "decoder decodes hex to model, and both stages accept it.",
            "decode_only": "Decoders decode hex to model, and both stages accept it. No encoder "
                           "is asked to produce these bytes.",
            "refused": "The firmware reports `rule` as the first rule broken, with the indices "
                       "listed (an index not listed is not compared), and at install the commit "
                       "answers `commit` with a human_detail that begins with `rule`. "
                       "console_issue, where not null, is the issue the Console's validator "
                       "raises for the document form of the case (console_document, where "
                       "given, is the authored value that rounds to the model's); null means "
                       "no document can express the defect.",
            "dictionary": "Judged as refused cases at install. At boot the bundle is accepted "
                          "and the listed widgets show UNAVAILABLE, resolved by name against "
                          "the fixture dictionary through the interpreter.",
            "unavailable_widgets": "[view, widget] pairs that resolve to UNAVAILABLE at boot "
                                   "against the fixture dictionary: an unknown or retired name, "
                                   "or a known signal of the wrong type or unit.",
        },
        "fixture": {
            "dictionary": {
                "canonical_text": fx.FIXTURE_DICTIONARY,
                "sha256_hex": fx.FIXTURE_SHA256,
                "note": "Written in the generator, never read from signals.yaml. engine_rpm f32 "
                        "rpm, coolant_c f32 degC, mil_on bool, and old_boost retired.",
            },
            "other_dictionary_sha256_hex": fx.OTHER_SHA256,
            "devices": fx.DEVICES,
            "stranger_device_id_hex": fx.STRANGER_DEVICE_ID_HEX,
            "panel_extents": {"DISPLAY_PROFILE_WAVESHARE_143_SH8601": [466, 466],
                              "DISPLAY_PROFILE_WAVESHARE_143_CO5300": [466, 466],
                              "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1": [280, 456],
                              "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2": [280, 456]},
            "console_profile_ids": {value: key for key, value in IR_PROFILES.items()},
            "max_encoded_bytes": MAX_ENCODED_BYTES,
        },
        "encode": encode_cases(),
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
        sys.stderr.write("gen_display_vectors: {0}\n".format(error))
        return EXIT_FAILED


if __name__ == "__main__":
    sys.exit(main())
