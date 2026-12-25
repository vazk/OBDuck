"""The fixture both display-bundle generators use: a dictionary, the Gauges, and the bundle model.

The fixture dictionary is canonical `obduck/sigdict-canonical/v1` text written here, never read
from `signals.yaml`: these are hand-authored vectors, and `schema/README.md` says they must not
move when the project's dictionary does. It holds the four signals D-094's vectors need: two f32
signals with units, one bool, and one retired name.

A bundle model is a dict shaped like `obduck.display.DisplayBundle`, with proto field names,
bytes as `<field>_hex`, enums by name (or by number when the value is unknown), and floats as
the binary32 value they encode to. A non-finite float is the string "NaN", "Infinity" or
"-Infinity", because JSON has no literal for one. A submessage key that is absent is a
submessage that is absent on the wire.
"""

import copy
import hashlib

from vector_common import f32, text_bytes, text_float, text_string

FIXTURE_DICTIONARY = (
    "obduck/sigdict-canonical/v1\n"
    "dictionary.name=display_fixture\n"
    "dictionary.revision=1\n"
    "dictionary.vehicle_profile=fixture\n"
    "dictionary.provisional=1\n"
    "topic.id=1\n"
    "topic.name=fixture\n"
    "group.engine.rate_hz=50\n"
    "slot.000.status=active\n"
    "slot.000.name=engine_rpm\n"
    "slot.000.unit=rpm\n"
    "slot.000.type=f32\n"
    "slot.000.group=engine\n"
    "slot.000.max_age_ms=200\n"
    "slot.000.log_hz=50\n"
    "slot.000.source=obd_pid:01.0c\n"
    "slot.001.status=active\n"
    "slot.001.name=coolant_c\n"
    "slot.001.unit=degC\n"
    "slot.001.type=f32\n"
    "slot.001.group=engine\n"
    "slot.001.max_age_ms=2000\n"
    "slot.001.log_hz=1\n"
    "slot.001.source=obd_pid:01.05\n"
    "slot.002.status=active\n"
    "slot.002.name=mil_on\n"
    "slot.002.unit=bool\n"
    "slot.002.type=bool\n"
    "slot.002.group=engine\n"
    "slot.002.max_age_ms=2000\n"
    "slot.002.log_hz=1\n"
    "slot.002.source=obd_pid:01.01\n"
    "slot.003.status=retired\n"
    "slot.003.name=old_boost\n"
    "slot.003.unit=kPa\n"
    "slot.003.type=f32\n"
)

# Another dictionary: the fixture at revision 2. Only its identity is used.
OTHER_DICTIONARY = FIXTURE_DICTIONARY.replace("dictionary.revision=1\n", "dictionary.revision=2\n")

FIXTURE_SHA256 = hashlib.sha256(FIXTURE_DICTIONARY.encode("ascii")).hexdigest()
OTHER_SHA256 = hashlib.sha256(OTHER_DICTIONARY.encode("ascii")).hexdigest()

PROFILES = {
    "DISPLAY_PROFILE_UNSPECIFIED": 0,
    "DISPLAY_PROFILE_WAVESHARE_143_SH8601": 1,
    "DISPLAY_PROFILE_WAVESHARE_143_CO5300": 2,
    "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1": 3,
    "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2": 4,
}
KINDS = {
    "WIDGET_KIND_UNSPECIFIED": 0,
    "WIDGET_KIND_DIAL": 1,
    "WIDGET_KIND_NUMBER": 2,
    "WIDGET_KIND_BAR": 3,
    "WIDGET_KIND_LAMP": 4,
}

HARDWARE_143 = "waveshare-amoled-143"
HARDWARE_164 = "waveshare-amoled-164"

# The Gauges a case is judged on. Every one is provisioned with FIXTURE_DICTIONARY; `panel` is
# the display profile its panel identified as at boot.
DEVICES = {
    "gauge_143_co5300": {
        "device_id_hex": "c0c1c2c3c4c5c6c7c8c9cacbcccdcecf",
        "hardware": HARDWARE_143,
        "panel": "DISPLAY_PROFILE_WAVESHARE_143_CO5300",
        "note": "The MVP board: the 1.43 round Gauge on its CO5300 panel (D-071, D-094 Q12).",
    },
    "gauge_143_sh8601": {
        "device_id_hex": "d0d1d2d3d4d5d6d7d8d9dadbdcdddedf",
        "hardware": HARDWARE_143,
        "panel": "DISPLAY_PROFILE_WAVESHARE_143_SH8601",
        "note": "The same board on its other panel controller.",
    },
    "gauge_164_v1": {
        "device_id_hex": "e0e1e2e3e4e5e6e7e8e9eaebecedeeef",
        "hardware": HARDWARE_164,
        "panel": "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1",
        "note": ("A portrait board. No MVP firmware has its board profile (D-094 Q12); the "
                 "profile is valid data, and this device exists so the format is tested at "
                 "280 x 456."),
    },
}

# A Gauge that is none of the above, for the wrong-device cases.
STRANGER_DEVICE_ID_HEX = "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff"

# The Console golden's palette, display_layout_ir_v1.json.
PALETTE = {
    "background_rgb": 0,
    "foreground_rgb": 15789800,
    "accent_rgb": 15246635,
    "muted_rgb": 7369583,
    "warning_rgb": 15686463,
}
COLOR_FIELDS = ("background_rgb", "foreground_rgb", "accent_rgb", "muted_rgb", "warning_rgb")


def style(kind, colors=None):
    return {"kind": kind, "colors": dict(PALETTE if colors is None else colors)}


def widget(kind, style_index, label, signal_name, expected_unit, minimum, maximum, decimals,
           dirty_epsilon, x, y, width, height):
    return {
        "kind": kind,
        "style_index": style_index,
        "label": label,
        "signal": {"signal_name": signal_name, "expected_unit": expected_unit},
        "scale": {"minimum": f32(minimum), "maximum": f32(maximum), "decimals": decimals,
                  "dirty_epsilon": f32(dirty_epsilon)},
        "bounds": {"x": x, "y": y, "width": width, "height": height},
    }


def envelope(device_name, profile=None, dictionary_sha256_hex=FIXTURE_SHA256):
    device = DEVICES[device_name]
    return {
        "format_version": 1,
        "target_device_id_hex": device["device_id_hex"],
        "target_hardware": device["hardware"],
        "display_profile": profile or device["panel"],
        "dictionary_sha256_hex": dictionary_sha256_hex,
        "follow_group": False,
        "default_view_index": 0,
        "styles": [],
        "views": [],
    }


def minimal_bundle():
    """One view, one number widget, one style, on the MVP board."""
    bundle = envelope("gauge_143_co5300")
    bundle["styles"] = [style("WIDGET_KIND_NUMBER")]
    bundle["views"] = [{
        "name": "Main",
        "widgets": [widget("WIDGET_KIND_NUMBER", 0, "RPM", "engine_rpm", "rpm",
                           0.0, 8000.0, 0, 25.0, 83, 183, 300, 100)],
    }]
    return bundle


def rich_bundle():
    """Three styles and two views, so a defect can sit at a nonzero view and widget index."""
    bundle = envelope("gauge_143_co5300")
    bundle["styles"] = [style("WIDGET_KIND_DIAL"), style("WIDGET_KIND_NUMBER"),
                        style("WIDGET_KIND_LAMP")]
    bundle["views"] = [
        {"name": "Engine",
         "widgets": [widget("WIDGET_KIND_DIAL", 0, "RPM", "engine_rpm", "rpm",
                            0.0, 8000.0, 0, 25.0, 0, 0, 466, 466)]},
        {"name": "Status",
         "widgets": [widget("WIDGET_KIND_NUMBER", 1, "COOLANT", "coolant_c", "degC",
                            -40.0, 160.0, 1, 0.5, 33, 100, 400, 150),
                     widget("WIDGET_KIND_LAMP", 2, "MIL", "mil_on", "",
                            0.0, 1.0, 0, 0.0, 183, 300, 100, 100)]},
    ]
    return bundle


def clone(bundle):
    return copy.deepcopy(bundle)


# --- Model to protoc text ------------------------------------------------------------------

def _enum(value):
    return str(value)


def _number(value):
    if isinstance(value, str):
        return {"NaN": "nan", "Infinity": "inf", "-Infinity": "-inf"}[value]
    return text_float(value)


def _colors_text(colors):
    parts = ["{0}: {1}".format(name, colors[name]) for name in COLOR_FIELDS
             if colors.get(name, 0) != 0]
    return "colors { " + " ".join(parts) + (" }" if parts else "}")


def widget_body_text(item):
    """The fields of one Widget in protoc text, without the `widgets { }` around them."""
    lines = []
    if item.get("kind", 0) not in (0, "WIDGET_KIND_UNSPECIFIED"):
        lines.append("kind: " + _enum(item["kind"]))
    if item.get("style_index", 0):
        lines.append("style_index: {0}".format(item["style_index"]))
    if item.get("label", ""):
        lines.append("label: " + text_string(item["label"]))
    if "signal" in item:
        signal = item["signal"]
        parts = []
        if signal.get("signal_name", ""):
            parts.append("signal_name: " + text_string(signal["signal_name"]))
        if signal.get("expected_unit", ""):
            parts.append("expected_unit: " + text_string(signal["expected_unit"]))
        lines.append("signal { " + " ".join(parts) + (" }" if parts else "}"))
    if "scale" in item:
        scale = item["scale"]
        parts = []
        for name in ("minimum", "maximum"):
            if _is_nonzero_float(scale.get(name, 0.0)):
                parts.append("{0}: {1}".format(name, _number(scale[name])))
        if scale.get("decimals", 0):
            parts.append("decimals: {0}".format(scale["decimals"]))
        if _is_nonzero_float(scale.get("dirty_epsilon", 0.0)):
            parts.append("dirty_epsilon: " + _number(scale["dirty_epsilon"]))
        lines.append("scale { " + " ".join(parts) + (" }" if parts else "}"))
    if "bounds" in item:
        bounds = item["bounds"]
        parts = ["{0}: {1}".format(name, bounds[name])
                 for name in ("x", "y", "width", "height") if bounds.get(name, 0)]
        lines.append("bounds { " + " ".join(parts) + (" }" if parts else "}"))
    return " ".join(lines)


def _widget_text(item):
    return "widgets { " + widget_body_text(item) + " }"


def _is_nonzero_float(value):
    # -0.0 is written: protoc encodes it, and the decode-only case needs its bytes.
    if isinstance(value, str):
        return True
    return value != 0.0 or str(value).startswith("-")


def to_protoc_text(bundle):
    """protoc text format for a model, fields in field-number order, defaults omitted."""
    lines = []
    if bundle.get("format_version", 0):
        lines.append("format_version: {0}".format(bundle["format_version"]))
    if bundle.get("target_device_id_hex", ""):
        lines.append("target_device_id: " + text_bytes(bytes.fromhex(bundle["target_device_id_hex"])))
    if bundle.get("target_hardware", ""):
        lines.append("target_hardware: " + text_string(bundle["target_hardware"]))
    if bundle.get("display_profile", 0) not in (0, "DISPLAY_PROFILE_UNSPECIFIED"):
        lines.append("display_profile: " + _enum(bundle["display_profile"]))
    if bundle.get("dictionary_sha256_hex", ""):
        lines.append("dictionary_sha256: " + text_bytes(bytes.fromhex(bundle["dictionary_sha256_hex"])))
    if bundle.get("follow_group", False):
        lines.append("follow_group: true")
    if bundle.get("default_view_index", 0):
        lines.append("default_view_index: {0}".format(bundle["default_view_index"]))
    for item in bundle.get("styles", []):
        parts = []
        if item.get("kind", 0) not in (0, "WIDGET_KIND_UNSPECIFIED"):
            parts.append("kind: " + _enum(item["kind"]))
        if "colors" in item:
            parts.append(_colors_text(item["colors"]))
        lines.append("styles { " + " ".join(parts) + (" }" if parts else "}"))
    for view in bundle.get("views", []):
        parts = []
        if view.get("name", ""):
            parts.append("name: " + text_string(view["name"]))
        for item in view.get("widgets", []):
            parts.append(_widget_text(item))
        lines.append("views { " + " ".join(parts) + (" }" if parts else "}"))
    return "\n".join(lines) + "\n"
