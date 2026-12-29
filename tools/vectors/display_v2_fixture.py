"""The fixture the format 2 display-bundle generator uses: a dictionary, the Gauges, the model.

The fixture dictionary is canonical `obduck/sigdict-canonical/v1` text written here, never read
from `signals.yaml`, for the reason display_fixture.py gives: these are hand-authored vectors,
and `schema/README.md` says they must not move when the project's dictionary does. It holds the
signals D-100's vectors need: three f32 signals with units (one of them `map_kpa`, for the
boost-in-bar conversion), one bool, and one retired name; then, appended as slots 5 to 8, the
four f32 signals the catalogue's rounded_ring screens also read (`vehicle_speed` kph,
`throttle_pct` pct, `intake_air_c` degC, `control_module_voltage_v` V), so each of those screens
installs on the fixture Gauge with every channel resolved. It is not format 1's fixture, whose
text stays as class 14 pins it.

A bundle model is a dict shaped like `obduck.display.DisplayBundleV2`, with proto field names,
bytes as `<field>_hex`, enums by name (or by number when the value has no name), and floats as
the binary32 value they encode to. A non-finite float is the string "NaN", "Infinity" or
"-Infinity". A submessage key that is absent is a submessage absent on the wire. A proto3
`optional` float (`warn_lo`, `warn_hi`, `target`, `origin`) is a key only when it is present on
the wire, and a present one is written even when it is 0.

A view's channels and reference points are flat lists in the model, as on the wire. The
builders take a widget with its own channels and points and lay the view out in widget order,
setting each widget's `channel_count` and `reference_point_count` (D-100's producer rule).
"""

import copy
import hashlib

from vector_common import f32, text_bytes, text_float, text_string

FIXTURE_DICTIONARY = (
    "obduck/sigdict-canonical/v1\n"
    "dictionary.name=display_v2_fixture\n"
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
    "slot.002.name=map_kpa\n"
    "slot.002.unit=kPa\n"
    "slot.002.type=f32\n"
    "slot.002.group=engine\n"
    "slot.002.max_age_ms=200\n"
    "slot.002.log_hz=50\n"
    "slot.002.source=obd_pid:01.0b\n"
    "slot.003.status=active\n"
    "slot.003.name=mil_on\n"
    "slot.003.unit=bool\n"
    "slot.003.type=bool\n"
    "slot.003.group=engine\n"
    "slot.003.max_age_ms=2000\n"
    "slot.003.log_hz=1\n"
    "slot.003.source=obd_pid:01.01\n"
    "slot.004.status=retired\n"
    "slot.004.name=old_boost\n"
    "slot.004.unit=kPa\n"
    "slot.004.type=f32\n"
    "slot.005.status=active\n"
    "slot.005.name=vehicle_speed\n"
    "slot.005.unit=kph\n"
    "slot.005.type=f32\n"
    "slot.005.group=engine\n"
    "slot.005.max_age_ms=200\n"
    "slot.005.log_hz=20\n"
    "slot.005.source=obd_pid:01.0d\n"
    "slot.006.status=active\n"
    "slot.006.name=throttle_pct\n"
    "slot.006.unit=pct\n"
    "slot.006.type=f32\n"
    "slot.006.group=engine\n"
    "slot.006.max_age_ms=200\n"
    "slot.006.log_hz=50\n"
    "slot.006.source=obd_pid:01.11\n"
    "slot.007.status=active\n"
    "slot.007.name=intake_air_c\n"
    "slot.007.unit=degC\n"
    "slot.007.type=f32\n"
    "slot.007.group=engine\n"
    "slot.007.max_age_ms=2000\n"
    "slot.007.log_hz=2\n"
    "slot.007.source=obd_pid:01.0f\n"
    "slot.008.status=active\n"
    "slot.008.name=control_module_voltage_v\n"
    "slot.008.unit=V\n"
    "slot.008.type=f32\n"
    "slot.008.group=engine\n"
    "slot.008.max_age_ms=2000\n"
    "slot.008.log_hz=2\n"
    "slot.008.source=obd_pid:01.42\n"
)

# Another dictionary: the fixture at revision 2. Only its identity is used.
OTHER_DICTIONARY = FIXTURE_DICTIONARY.replace("dictionary.revision=1\n", "dictionary.revision=2\n")

FIXTURE_SHA256 = hashlib.sha256(FIXTURE_DICTIONARY.encode("ascii")).hexdigest()
OTHER_SHA256 = hashlib.sha256(OTHER_DICTIONARY.encode("ascii")).hexdigest()

# display.proto's enums, by name. Profile 5, the 1.75 inch board, has no name in display.proto
# yet (D-100 names it once its panel controller is identified), so a model writes it as 5.
PROFILES = {
    "DISPLAY_PROFILE_UNSPECIFIED": 0,
    "DISPLAY_PROFILE_WAVESHARE_143_SH8601": 1,
    "DISPLAY_PROFILE_WAVESHARE_143_CO5300": 2,
    "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1": 3,
    "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2": 4,
}
PROFILE_175 = 5
GAUGE_STYLES = ("GAUGE_STYLE_UNSPECIFIED", "GAUGE_STYLE_ROUNDED_RING", "GAUGE_STYLE_NEEDLE_DIAL",
                "GAUGE_STYLE_GLOW_ARC", "GAUGE_STYLE_FLAT_BLOCK", "GAUGE_STYLE_LED_SEGMENTS",
                "GAUGE_STYLE_TICK_SCALE", "GAUGE_STYLE_FINE_LINE")
VALUE_FONTS = ("VALUE_FONT_UNSPECIFIED", "VALUE_FONT_NUNITO_800", "VALUE_FONT_OUTFIT_500",
               "VALUE_FONT_INTER_600", "VALUE_FONT_MANROPE_700",
               "VALUE_FONT_BARLOW_CONDENSED_600", "VALUE_FONT_OSWALD_500",
               "VALUE_FONT_JOST_500", "VALUE_FONT_RUSSO_ONE_400", "VALUE_FONT_ORBITRON_600",
               "VALUE_FONT_AUDIOWIDE_400", "VALUE_FONT_BEBAS_NEUE_400",
               "VALUE_FONT_SPACE_GROTESK_600", "VALUE_FONT_TEKO_600",
               "VALUE_FONT_SAIRA_CONDENSED_700", "VALUE_FONT_SHARE_TECH_MONO_400",
               "VALUE_FONT_SAIRA_CONDENSED_600", "VALUE_FONT_CHAKRA_PETCH_600",
               "VALUE_FONT_INTER_300", "VALUE_FONT_JETBRAINS_MONO_500")
DISPLAY_UNITS = ("DISPLAY_UNIT_UNSPECIFIED", "DISPLAY_UNIT_BAR", "DISPLAY_UNIT_PSI",
                 "DISPLAY_UNIT_KPA", "DISPLAY_UNIT_DEGC", "DISPLAY_UNIT_DEGF",
                 "DISPLAY_UNIT_KPH", "DISPLAY_UNIT_MPH", "DISPLAY_UNIT_RPM", "DISPLAY_UNIT_PCT",
                 "DISPLAY_UNIT_V", "DISPLAY_UNIT_AFR", "DISPLAY_UNIT_LAMBDA", "DISPLAY_UNIT_G",
                 "DISPLAY_UNIT_COUNT")

SHOW_VALUE = 1
SHOW_LABEL = 2
SHOW_PEAK = 4
SHOW_LEVEL_BAR = 8

HARDWARE_143 = "waveshare-amoled-143"
HARDWARE_OTHER = "waveshare-amoled-175"

# The Gauges a case is judged on: D-100's two round 1.43 inch panels. Each is provisioned with
# FIXTURE_DICTIONARY; `panel` is the display profile its panel identified as at boot. The image
# on both has every GaugeStyle, ValueFont and DisplayUnit value display.proto lists (IMAGE).
DEVICES = {
    "gauge_143_co5300": {
        "device_id_hex": "c0c1c2c3c4c5c6c7c8c9cacbcccdcecf",
        "hardware": HARDWARE_143,
        "panel": "DISPLAY_PROFILE_WAVESHARE_143_CO5300",
        "note": "The MVP board: the 1.43 round Gauge on its CO5300 panel (D-071, D-100).",
    },
    "gauge_143_sh8601": {
        "device_id_hex": "d0d1d2d3d4d5d6d7d8d9dadbdcdddedf",
        "hardware": HARDWARE_143,
        "panel": "DISPLAY_PROFILE_WAVESHARE_143_SH8601",
        "note": "The same board on its other panel controller.",
    },
}

IMAGE = {
    "gauge_styles": list(GAUGE_STYLES[1:]),
    "value_fonts": list(VALUE_FONTS[1:]),
    "display_units": list(DISPLAY_UNITS),
    "note": ("The fixture Gauge's image supports every GaugeStyle, ValueFont and DisplayUnit "
             "value in display.proto, so STYLE_UNSUPPORTED, VALUE_FONT_UNSUPPORTED and "
             "DISPLAY_UNIT_INVALID are reached only by 0 or a value display.proto does not "
             "list. DISPLAY_UNIT_UNSPECIFIED is in the unit table: it is a lamp channel's unit."),
}

# The geometry each format 2 profile names. Profile 5's matches the 1.43 inch board's (D-100).
PANEL_EXTENTS = {"DISPLAY_PROFILE_WAVESHARE_143_SH8601": [466, 466],
                 "DISPLAY_PROFILE_WAVESHARE_143_CO5300": [466, 466],
                 str(PROFILE_175): [466, 466]}

# A Gauge that is none of the above, for the wrong-device cases.
STRANGER_DEVICE_ID_HEX = "f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff"

# A rounded_ring palette, with the two roles format 2 adds.
PALETTE = {
    "background_rgb": 0,
    "foreground_rgb": 15789800,
    "accent_rgb": 15246635,
    "muted_rgb": 7369583,
    "warning_rgb": 15686463,
    "track_rgb": 2631720,
    "accent2_rgb": 4766456,
}
COLOR_FIELDS = ("background_rgb", "foreground_rgb", "accent_rgb", "muted_rgb", "warning_rgb",
                "track_rgb", "accent2_rgb")
CHANNEL_FLOATS = ("gain", "offset", "minimum", "maximum", "dirty_epsilon")
OPTIONAL_FLOATS = ("warn_lo", "warn_hi", "target", "origin")


# --- Model builders --------------------------------------------------------------------------

def style(gauge_style="GAUGE_STYLE_ROUNDED_RING", value_font="VALUE_FONT_NUNITO_800",
          colors=None, light_face=False):
    return {"colors": dict(PALETTE if colors is None else colors), "style": gauge_style,
            "value_font": value_font, "light_face": light_face}


def channel(signal_name, source_unit, unit, minimum, maximum, decimals=0, dirty_epsilon=0.0,
            gain=1.0, offset=0.0, label="", warn_lo=None, warn_hi=None, target=None,
            origin=None):
    item = {"label": label, "signal_name": signal_name, "source_unit": source_unit,
            "unit": unit, "gain": f32(gain), "offset": f32(offset), "minimum": f32(minimum),
            "maximum": f32(maximum), "decimals": decimals, "dirty_epsilon": f32(dirty_epsilon)}
    for name, value in (("warn_lo", warn_lo), ("warn_hi", warn_hi), ("target", target),
                        ("origin", origin)):
        if value is not None:
            item[name] = f32(value)
    return item


def lamp_channel(signal_name="mil_on", label=""):
    """A lamp channel: source unit bool, no unit, every numeric field unset."""
    return {"label": label, "signal_name": signal_name, "source_unit": "bool",
            "unit": "DISPLAY_UNIT_UNSPECIFIED", "gain": 0.0, "offset": 0.0, "minimum": 0.0,
            "maximum": 0.0, "decimals": 0, "dirty_epsilon": 0.0}


def point(x, y):
    return {"x": f32(x), "y": f32(y)}


def widget(kind, style_index, x, y, width, height, channels, variant=0,
           flags=SHOW_VALUE | SHOW_LABEL, param=0, reference_points=()):
    """A widget with its own channels and points, before view() lays them out."""
    return {
        "widget": {"kind": kind, "style_index": style_index,
                   "bounds": {"x": x, "y": y, "width": width, "height": height},
                   "channel_count": len(channels), "variant": variant, "flags": flags,
                   "param": param, "reference_point_count": len(reference_points)},
        "channels": [dict(item) for item in channels],
        "reference_points": [dict(item) for item in reference_points],
    }


def view(name, widgets):
    """A ViewV2: the widgets, then their channels and points in widget order."""
    return {"name": name,
            "widgets": [item["widget"] for item in widgets],
            "channels": [entry for item in widgets for entry in item["channels"]],
            "reference_points": [entry for item in widgets for entry in item["reference_points"]]}


def envelope(device_name, profile=None, dictionary_sha256_hex=FIXTURE_SHA256):
    device = DEVICES[device_name]
    return {
        "format_version": 2,
        "target_device_id_hex": device["device_id_hex"],
        "target_hardware": device["hardware"],
        "display_profile": device["panel"] if profile is None else profile,
        "dictionary_sha256_hex": dictionary_sha256_hex,
        "follow_group": False,
        "default_view_index": 0,
        "styles": [],
        "views": [],
        "brightness_percent": 0,
    }


def rpm_channel(**overrides):
    values = dict(signal_name="engine_rpm", source_unit="rpm", unit="DISPLAY_UNIT_RPM",
                  minimum=0.0, maximum=8000.0, decimals=0, dirty_epsilon=25.0, label="RPM")
    values.update(overrides)
    return channel(**values)


def coolant_channel(**overrides):
    values = dict(signal_name="coolant_c", source_unit="degC", unit="DISPLAY_UNIT_DEGC",
                  minimum=-40.0, maximum=160.0, decimals=0, dirty_epsilon=1.0, label="COOLANT")
    values.update(overrides)
    return channel(**values)


def boost_channel(**overrides):
    """Boost in bar from map_kpa: 0.01 x kPa - 1.013, D-100's preset."""
    values = dict(signal_name="map_kpa", source_unit="kPa", unit="DISPLAY_UNIT_BAR",
                  minimum=-1.0, maximum=2.0, decimals=2, dirty_epsilon=0.01, gain=0.01,
                  offset=-1.013, label="BOOST")
    values.update(overrides)
    return channel(**values)


def minimal_bundle():
    """One style, one view, one number widget with one channel, on the MVP board."""
    bundle = envelope("gauge_143_co5300")
    bundle["styles"] = [style()]
    bundle["views"] = [view("Main", [
        widget("WIDGET_KIND_NUMBER", 0, 83, 183, 300, 100, [rpm_channel()])])]
    return bundle


def rich_widgets():
    """View 1 of rich_bundle(), as widgets, so a case can add one before laying it out."""
    return [
        widget("WIDGET_KIND_NUMBER", 1, 33, 40, 400, 120,
               [coolant_channel(decimals=1, dirty_epsilon=0.5, warn_hi=110.0)]),
        widget("WIDGET_KIND_DUAL", 2, 33, 170, 400, 150,
               [boost_channel(target=1.2, warn_hi=1.5),
                coolant_channel(label="WATER", warn_hi=115.0, origin=40.0)]),
        widget("WIDGET_KIND_LAMP", 0, 183, 330, 100, 100, [lamp_channel(label="MIL")],
               flags=SHOW_LABEL),
    ]


def rich_bundle(extra=None):
    """Three styles and two views, so a defect can sit at a nonzero view, widget and channel.

    View 0 is one dial. View 1 is a number (channel 0 of the list), a dual (channels 1 and 2)
    and a lamp (channel 3), and `extra`, when given, as widget 3 after them."""
    bundle = envelope("gauge_143_co5300")
    bundle["styles"] = [style(),
                        style("GAUGE_STYLE_NEEDLE_DIAL", "VALUE_FONT_OSWALD_500"),
                        style("GAUGE_STYLE_GLOW_ARC", "VALUE_FONT_ORBITRON_600",
                              light_face=True)]
    widgets = rich_widgets() + ([extra] if extra is not None else [])
    bundle["views"] = [
        view("Engine", [widget("WIDGET_KIND_DIAL", 0, 0, 0, 466, 466,
                               [rpm_channel(warn_hi=6500.0, target=7000.0)],
                               flags=SHOW_VALUE | SHOW_LABEL | SHOW_PEAK)]),
        view("Status", widgets),
    ]
    return bundle


def clone(bundle):
    return copy.deepcopy(bundle)


# --- Model to protoc text --------------------------------------------------------------------

def _number(value):
    if isinstance(value, str):
        return {"NaN": "nan", "Infinity": "inf", "-Infinity": "-inf"}[value]
    return text_float(value)


def _is_nonzero_float(value):
    # -0.0 is written: protoc encodes it, and the decode-only case needs its bytes.
    if isinstance(value, str):
        return True
    return value != 0.0 or str(value).startswith("-")


def _is_set_enum(value, unspecified):
    return value not in (0, unspecified)


def _block(name, parts):
    return name + " { " + " ".join(parts) + (" }" if parts else "}")


def colors_text(colors):
    return _block("colors", ["{0}: {1}".format(name, colors[name]) for name in COLOR_FIELDS
                             if colors.get(name, 0) != 0])


def style_body(item):
    parts = []
    if "colors" in item:
        parts.append(colors_text(item["colors"]))
    if _is_set_enum(item.get("style", 0), "GAUGE_STYLE_UNSPECIFIED"):
        parts.append("style: {0}".format(item["style"]))
    if _is_set_enum(item.get("value_font", 0), "VALUE_FONT_UNSPECIFIED"):
        parts.append("value_font: {0}".format(item["value_font"]))
    if item.get("light_face", False):
        parts.append("light_face: true")
    return parts


def channel_body(item):
    """The fields of one Channel in protoc text, in field-number order."""
    parts = []
    for name in ("label", "signal_name", "source_unit"):
        if item.get(name, ""):
            parts.append("{0}: {1}".format(name, text_string(item[name])))
    if _is_set_enum(item.get("unit", 0), "DISPLAY_UNIT_UNSPECIFIED"):
        parts.append("unit: {0}".format(item["unit"]))
    for name in ("gain", "offset", "minimum", "maximum"):
        if _is_nonzero_float(item.get(name, 0.0)):
            parts.append("{0}: {1}".format(name, _number(item[name])))
    if item.get("decimals", 0):
        parts.append("decimals: {0}".format(item["decimals"]))
    if _is_nonzero_float(item.get("dirty_epsilon", 0.0)):
        parts.append("dirty_epsilon: " + _number(item["dirty_epsilon"]))
    for name in OPTIONAL_FLOATS:
        # proto3 `optional`: present is written, even when it is 0.
        if name in item:
            parts.append("{0}: {1}".format(name, _number(item[name])))
    return parts


def widget_body(item):
    parts = []
    if _is_set_enum(item.get("kind", 0), "WIDGET_KIND_UNSPECIFIED"):
        parts.append("kind: {0}".format(item["kind"]))
    if item.get("style_index", 0):
        parts.append("style_index: {0}".format(item["style_index"]))
    if "bounds" in item:
        bounds = item["bounds"]
        parts.append(_block("bounds", ["{0}: {1}".format(name, bounds[name])
                                       for name in ("x", "y", "width", "height")
                                       if bounds.get(name, 0)]))
    for name in ("channel_count", "variant", "flags", "param", "reference_point_count"):
        if item.get(name, 0):
            parts.append("{0}: {1}".format(name, item[name]))
    return parts


def point_body(item):
    return ["{0}: {1}".format(name, _number(item[name])) for name in ("x", "y")
            if _is_nonzero_float(item.get(name, 0.0))]


def view_body(item, channels=True):
    """The fields of one ViewV2 in protoc text; without `channels`, its channel list is left
    out (for a case that frames a channel by hand)."""
    parts = []
    if item.get("name", ""):
        parts.append("name: " + text_string(item["name"]))
    for entry in item.get("widgets", []):
        parts.append(_block("widgets", widget_body(entry)))
    if channels:
        for entry in item.get("channels", []):
            parts.append(_block("channels", channel_body(entry)))
    for entry in item.get("reference_points", []):
        parts.append(_block("reference_points", point_body(entry)))
    return parts


def to_protoc_text(bundle):
    """protoc text format for a DisplayBundleV2 model: fields in field-number order, defaults
    omitted, proto3 `optional` floats written whenever present."""
    lines = []
    if bundle.get("format_version", 0):
        lines.append("format_version: {0}".format(bundle["format_version"]))
    if bundle.get("target_device_id_hex", ""):
        lines.append("target_device_id: " +
                     text_bytes(bytes.fromhex(bundle["target_device_id_hex"])))
    if bundle.get("target_hardware", ""):
        lines.append("target_hardware: " + text_string(bundle["target_hardware"]))
    if _is_set_enum(bundle.get("display_profile", 0), "DISPLAY_PROFILE_UNSPECIFIED"):
        lines.append("display_profile: {0}".format(bundle["display_profile"]))
    if bundle.get("dictionary_sha256_hex", ""):
        lines.append("dictionary_sha256: " +
                     text_bytes(bytes.fromhex(bundle["dictionary_sha256_hex"])))
    if bundle.get("follow_group", False):
        lines.append("follow_group: true")
    if bundle.get("default_view_index", 0):
        lines.append("default_view_index: {0}".format(bundle["default_view_index"]))
    for item in bundle.get("styles", []):
        lines.append(_block("styles", style_body(item)))
    for item in bundle.get("views", []):
        lines.append(_block("views", view_body(item)))
    if bundle.get("brightness_percent", 0):
        lines.append("brightness_percent: {0}".format(bundle["brightness_percent"]))
    return "\n".join(lines) + "\n"
