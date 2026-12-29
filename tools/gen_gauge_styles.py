#!/usr/bin/env python3
"""Generate the Gauge style tables from `schema/gauge_styles/*/style.json` (GV5, D-100).

    schema/gauge_styles/index.json, <style_id>/style.json, _system/
    schema/gauge_catalogue/types.json        the unit text
    schema/display.proto                     the GaugeStyle, ValueFont and DisplayUnit numbers
        -> schema/generated/gauge_styles_generated.hpp   C++ constexpr tables, for the Gauge
        -> schema/generated/gauge_styles.ts              the same tables, in TypeScript
        -> app_console/src/display_studio/preview/gauge_styles_generated.ts
                                                         the Console's copy of gauge_styles.ts

    python3 tools/gen_gauge_styles.py           write every output
    python3 tools/gen_gauge_styles.py --check   write nothing; fail if any output is stale

style.json is the source and nobody edits the tables by hand (docs/18-gauge-styles.md). The
generator reads every style in index.json, not only the one the firmware draws today, so a style
whose file the generator cannot read fails here before anyone draws it.

What the tables hold, per style:

- palettes: the seven roles as RGB565 and RGB888, the listed blends, the face, the value font and
  its value_scale;
- the blend rules, so a palette carried in a bundle (whose blends the bundle does not carry) is
  blended the same way;
- the type steps and the baseline rule, with needle_dial's numeral steps (its numerals are drawn in
  the value face, D-106; a style without numerals has none);
- per kind: the geometry ratios (every field of style.json's `geometry`, as typed structs derived
  from the union of all seven styles, so one C++ type serves every style), the draw order as
  parts with parsed colour rules, the size steps as bit masks of parts, and the content shapes;
- the overlays, the warning blink and hysteresis, and the indicator easing;
- the three system screens, read from their SVGs;
- the unit text table, DisplayUnit to UTF-8.

A colour rule or a draw-order string the generator does not understand is an error, not a guess.
"""

import argparse
import difflib
import io
import json
import math
import os
import re
import sys
import xml.etree.ElementTree as ET

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import check_gauge_enums  # noqa: E402  (display.proto's enum reader, shared)

GENERATOR = "tools/gen_gauge_styles.py"
HPP_NAME = "gauge_styles_generated.hpp"
TS_NAME = "gauge_styles.ts"
# The Console compiles only app_console/src, so it gets its own copy, written here like
# gen_schema.py's Console signals rather than copied by hand.
DEFAULT_CONSOLE_STYLES = os.path.join(
    REPO_ROOT, "app_console", "src", "display_studio", "preview", "gauge_styles_generated.ts"
)

ROLES = ["background", "foreground", "accent", "muted", "warning", "track", "accent2"]
KINDS = ["dial", "number", "bar", "lamp", "dual", "columns", "gforce", "strip", "xy"]
# Strings in geometry that are a closed set, emitted as enums rather than text.
ENUM_FIELDS = {
    "end_caps": ("EndCaps", ["round", "butt"]),
    "indicator_mode": ("IndicatorMode", ["fill", "segments", "ticks", "needle"]),
    "plot_mode": ("PlotMode", ["fill", "line", "steps", "bars"]),
}
SHAPES = ["circle", "rect"]


class GenerationError(Exception):
    pass


def read_json(path):
    with io.open(path, encoding="utf-8") as handle:
        return json.load(handle)


# ---------------------------------------------------------------------------- colours

def parse_hex(text, where):
    if not re.match(r"^#[0-9A-Fa-f]{6}$", text or ""):
        raise GenerationError("%s: %r is not a #RRGGBB colour" % (where, text))
    return int(text[1:], 16)


def rgb565_of(rgb888):
    r, g, b = (rgb888 >> 16) & 0xFF, (rgb888 >> 8) & 0xFF, rgb888 & 0xFF
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def colour(entry, where):
    rgb = parse_hex(entry.get("hex"), where)
    listed = entry.get("rgb565")
    if listed is None or int(listed, 16) != rgb565_of(rgb):
        raise GenerationError("%s: rgb565 %r does not match %s (0x%04X)" % (where, listed, entry.get("hex"), rgb565_of(rgb)))
    return rgb


def blend888(top, base, alpha):
    """gen.py's blend: each channel round(top * a + base * (1 - a))."""
    out = 0
    for shift in (16, 8, 0):
        t, b = (top >> shift) & 0xFF, (base >> shift) & 0xFF
        out |= int(round(t * alpha + b * (1 - alpha))) << shift
    return out


BLEND_OF = re.compile(r"^(\w+) (\d+(?:\.\d+)?)% over (\w+)$")


def parse_blend_rule(text, where):
    match = BLEND_OF.match(text)
    if not match or match.group(1) not in ROLES or match.group(3) not in ROLES:
        raise GenerationError("%s: blend %r is not '<role> N%% over <role>'" % (where, text))
    return dict(top=match.group(1), alpha=float(match.group(2)) / 100.0, base=match.group(3), text=text)


# ---------------------------------------------------------------------------- draw order

def part_names(text, where):
    """'warning_band_hi / warning_band_lo' -> two parts; 'ring_1..3' -> ring; 'colN_track' -> col_track."""
    names = []
    for piece in re.split(r"\s*/\s*|\s*,\s*", text.strip()):
        name = piece.strip()
        name = re.sub(r"^colN_", "col_", name)
        name = re.sub(r"_1\.\.(\d+|N)$", "", name)
        name = re.sub(r"_\*$", "", name)
        if not re.match(r"^[a-z][a-z0-9_]*$", name):
            raise GenerationError("%s: part %r" % (where, piece))
        names.append(name)
    return names


ROLE_WORD = r"(background|foreground|accent2|accent|muted|warning|track)"


def parse_colour_rule(text, blends, where):
    """A draw-order colour string -> {base, warning, no_data, alternate, blocked, dashed}.

    base is ('role', name), ('blend', name) or ('glow', None): a glow layer takes the blend of the
    indicator's own colour over background for its layer."""
    rule = dict(base=None, warning=None, no_data=None, alternate=None, blocked=None, dashed=False)
    clauses = [c.strip() for c in text.split(";")]
    first = clauses[0]
    head, _, tail = first.partition(",")
    tail = tail.strip()
    if tail:
        if tail.startswith("dashed"):
            rule["dashed"] = True
        elif not re.match(r"^(in place of|when both|width grows|thin arc|label font|value font|drawn first)", tail):
            raise GenerationError("%s: colour %r: unknown qualifier %r" % (where, text, tail))
    head = head.strip()
    if head.startswith("blend of the indicator colour") or head.startswith("blend of each indicator colour"):
        rule["base"] = ("glow", None)
    elif head.startswith("blend:"):
        spec = head[len("blend:"):].strip()
        found = [name for name, b in blends.items() if b["text"] == spec]
        if len(found) != 1:
            raise GenerationError("%s: colour %r names no listed blend" % (where, text))
        rule["base"] = ("blend", found[0])
    else:
        match = re.match(r"^" + ROLE_WORD + r"( when on| for the highest)?$", head)
        if not match:
            raise GenerationError("%s: colour %r: %r is not a role" % (where, text, head))
        rule["base"] = ("role", match.group(1))
    for clause in clauses[1:]:
        if clause.startswith("drawn first"):
            continue
        patterns = (
            (r"^" + ROLE_WORD + r"( in the warning state| beyond a threshold)?$", "warning"),
            (r"^" + ROLE_WORD + r"( outline)? for no_data$", "no_data"),
            (r"^" + ROLE_WORD + r" (when off|otherwise)$", "alternate"),
            (r"^" + ROLE_WORD + r"( outline)? for blocked$", "blocked"),
        )
        for pattern, slot in patterns:
            match = re.match(pattern, clause)
            if match:
                if rule[slot] is not None:
                    raise GenerationError("%s: colour %r sets %s twice" % (where, text, slot))
                rule[slot] = ("role", match.group(1))
                break
        else:
            raise GenerationError("%s: colour %r: clause %r is not understood" % (where, text, clause))
    return rule


# ---------------------------------------------------------------------------- generic schema

MISSING = object()


def pascal(text):
    return "".join(part[:1].upper() + part[1:] for part in re.split(r"[_\W]+", text) if part)


def is_index_dict(value):
    return isinstance(value, dict) and value and all(re.match(r"^\d+$", k) for k in value)


def derive(values, name, where):
    """The type of a field from its value in every style: a nested schema node."""
    present = [v for v in values if v is not MISSING]
    if not present:
        raise GenerationError("%s: no style has a value" % where)
    if all(isinstance(v, dict) and not is_index_dict(v) for v in present):
        keys = []
        for v in present:
            for k in v:
                if k not in keys:
                    keys.append(k)
        fields = []
        for k in keys:
            fields.append((k, derive([v.get(k, MISSING) if v is not MISSING else MISSING for v in values], k, where + "." + k)))
        return dict(t="struct", name=name, fields=fields, optional=any(v is MISSING for v in values))
    if all(is_index_dict(v) for v in present):
        length = max(max(int(k) for k in v) for v in present) + 1
        flat = []
        for v in values:
            if v is MISSING:
                flat.append(MISSING)
                continue
            for i in range(length):
                flat.append(v.get(str(i), MISSING))
        element = derive(flat, name, where + "[]")
        return dict(t="indexed", length=length, element=element)
    if all(isinstance(v, list) for v in present):
        items = [item for v in present for item in v]
        length = max(len(v) for v in present)
        if items and all(isinstance(i, dict) for i in items):
            element = derive(items, name, where + "[]")
        elif all(isinstance(i, (int, float)) and not isinstance(i, bool) for i in items):
            element = dict(t="float")
        else:
            raise GenerationError("%s: a list of mixed values" % where)
        return dict(t="list", length=max(length, 1), element=element)
    if all(isinstance(v, bool) for v in present):
        return dict(t="bool")
    if all(v is None or (isinstance(v, (int, float)) and not isinstance(v, bool)) for v in present):
        return dict(t="float")
    if all(isinstance(v, str) for v in present):
        if name in ENUM_FIELDS:
            enum_name, members = ENUM_FIELDS[name]
            for v in present:
                if v not in members:
                    raise GenerationError("%s: %r is not one of %s" % (where, v, members))
            return dict(t="enum", enum=enum_name)
        return dict(t="string")
    raise GenerationError("%s: values of different types: %r" % (where, present))


def struct_defs(node, prefix, out):
    """Collects (C++ name, node) for every struct in a schema node, innermost first."""
    if node["t"] == "struct":
        cname = prefix
        for field, child in node["fields"]:
            struct_defs(child, prefix + pascal(field), out)
        node["cname"] = cname
        out.append((cname, node))
    elif node["t"] in ("indexed", "list"):
        struct_defs(node["element"], prefix, out)


def cpp_type(node):
    t = node["t"]
    if t == "struct":
        return node["cname"], ""
    if t in ("indexed", "list"):
        inner, _ = cpp_type(node["element"])
        return inner, "[%d]" % node["length"]
    return {"float": ("float", ""), "bool": ("bool", ""), "string": ("const char*", ""),
            "enum": (node.get("enum"), "")}[t]


def ts_type(node):
    t = node["t"]
    if t == "struct":
        return node["cname"] + (" | null" if node["optional"] else "")
    if t in ("indexed", "list"):
        return "readonly (%s)[]" % ts_type(node["element"])
    return {"float": "number | null", "bool": "boolean", "string": "string | null", "enum": node.get("enum")}[t]


def fmt_float(value):
    if value is None or (isinstance(value, float) and math.isnan(value)):
        return None
    text = repr(float(value))
    if "e" in text or "E" in text:
        text = "%.9g" % float(value)
    return text


def cpp_value(node, value, indent):
    t = node["t"]
    pad = " " * indent
    if t == "struct":
        parts = []
        if value is MISSING:
            return "{}"
        for field, child in node["fields"]:
            parts.append(cpp_value(child, value.get(field, MISSING), indent + 4))
        if node["optional"]:
            parts.append("true")
        return "{" + ", ".join(parts) + "}"
    if t == "indexed":
        items = [] if value is MISSING else [value.get(str(i), MISSING) for i in range(node["length"])]
        return "{" + ", ".join(cpp_value(node["element"], v, indent) for v in items) + "}"
    if t == "list":
        items = [] if value is MISSING else list(value)
        body = ", ".join(cpp_value(node["element"], v, indent) for v in items)
        return "{" + body + "}"
    if t == "float":
        text = None if value is MISSING else fmt_float(value)
        return "UNSET" if text is None else text + "f"
    if t == "bool":
        return "true" if value is True else "false"
    if t == "string":
        return "nullptr" if value is MISSING or value is None else cpp_string(value)
    if t == "enum":
        enum_name, members = ENUM_FIELDS_BY_ENUM[node["enum"]]
        if value is MISSING:
            return "%s::%s" % (enum_name, members[0].upper())
        return "%s::%s" % (enum_name, value.upper())
    raise AssertionError(t)


ENUM_FIELDS_BY_ENUM = {v[0]: v for v in ENUM_FIELDS.values()}


def list_count_fields(node, value):
    """The *_count members the C++ structs carry for every list field."""
    return None


def cpp_string(text):
    out = []
    for byte in text.encode("utf-8"):
        if byte == 0x22 or byte == 0x5C:
            out.append("\\" + chr(byte))
        elif 0x20 <= byte < 0x7F:
            out.append(chr(byte))
        else:
            out.append("\\x%02X\" \"" % byte)
    return '"' + "".join(out) + '"'


def ts_value(node, value):
    t = node["t"]
    if t == "struct":
        if value is MISSING:
            return "null"
        parts = ["%s: %s" % (field, ts_value(child, value.get(field, MISSING))) for field, child in node["fields"]]
        return "{ " + ", ".join(parts) + " }"
    if t == "indexed":
        if value is MISSING:
            return "[]"
        return "[" + ", ".join(ts_value(node["element"], value.get(str(i), MISSING)) for i in range(node["length"])) + "]"
    if t == "list":
        if value is MISSING:
            return "[]"
        return "[" + ", ".join(ts_value(node["element"], v) for v in value) + "]"
    if t == "float":
        text = None if value is MISSING else fmt_float(value)
        return "null" if text is None else text.rstrip("0").rstrip(".") if "." in text else text
    if t == "bool":
        return "true" if value is True else "false"
    if t == "string":
        return "null" if value is MISSING or value is None else json.dumps(value)
    if t == "enum":
        return json.dumps(value if value is not MISSING else ENUM_FIELDS_BY_ENUM[node["enum"]][1][0])
    raise AssertionError(t)


# ---------------------------------------------------------------------------- reading the sources

def read_sources(schema_dir):
    index = read_json(os.path.join(schema_dir, "gauge_styles", "index.json"))
    enums = check_gauge_enums.proto_enums(os.path.join(schema_dir, "display.proto"))
    style_numbers = dict(enums.get("GaugeStyle", []))
    font_numbers = dict(enums.get("ValueFont", []))
    unit_numbers = dict(enums.get("DisplayUnit", []))
    styles = []
    for entry in index["styles"]:
        sid = entry["style_id"]
        style = read_json(os.path.join(schema_dir, "gauge_styles", sid, "style.json"))
        if style.get("style_id") != sid:
            raise GenerationError("%s/style.json: style_id is %r" % (sid, style.get("style_id")))
        number = style_numbers.get("GAUGE_STYLE_" + sid.upper())
        if number is None:
            raise GenerationError("%s: display.proto has no GAUGE_STYLE_%s" % (sid, sid.upper()))
        style["_number"] = number
        missing = [k for k in KINDS if k not in style.get("kinds", {})]
        if missing:
            raise GenerationError("%s: kinds %s are missing" % (sid, missing))
        styles.append(style)
    types = read_json(os.path.join(schema_dir, "gauge_catalogue", "types.json"))
    units = []
    for quantity in types["units"].values():
        for unit_id, option in quantity["options"].items():
            number = unit_numbers.get("DISPLAY_UNIT_" + unit_id.upper())
            if number is None:
                raise GenerationError("types.json: unit %r has no DisplayUnit value" % unit_id)
            known = [u for u in units if u["id"] == unit_id]
            if known:
                if known[0]["text"] != option["text"]:
                    raise GenerationError("types.json: unit %r has two texts" % unit_id)
                continue
            units.append(dict(id=unit_id, number=number, text=option["text"]))
    units.sort(key=lambda u: u["number"])
    system = read_system(os.path.join(schema_dir, "gauge_styles", "_system"))
    return dict(styles=styles, font_numbers=font_numbers, units=units, system=system)


SVG_NS = "{http://www.w3.org/2000/svg}"
ARC_PATH = re.compile(r"^M([-\d.]+) ([-\d.]+)A([-\d.]+) ([-\d.]+) 0 (\d) 1 ([-\d.]+) ([-\d.]+)$")


def read_system(system_dir):
    meta = read_json(os.path.join(system_dir, "system.json"))
    colours = {name: parse_hex(value, "system.json " + name) for name, value in meta["colors"].items()}
    by_hex = {}
    for name, value in colours.items():
        by_hex.setdefault(value, name)
    screens = []
    for name, screen in meta["screens"].items():
        root = ET.parse(os.path.join(system_dir, screen["svg"])).getroot()
        prims = []
        for element in root:
            tag = element.tag.replace(SVG_NS, "")
            eid = element.get("id", "")
            if eid == "panel":
                continue

            def role(attribute):
                value = parse_hex(element.get(attribute), "%s %s" % (screen["svg"], eid))
                if value not in by_hex:
                    raise GenerationError("%s: %s's colour is not one of system.json's" % (screen["svg"], eid))
                return by_hex[value]
            if tag == "circle" and element.get("fill") == "none":
                prims.append(dict(id=eid, type="ring", cx=float(element.get("cx")), cy=float(element.get("cy")),
                                  r=float(element.get("r")), width=float(element.get("stroke-width")), a0=0.0, a1=360.0,
                                  colour=role("stroke")))
            elif tag == "circle":
                prims.append(dict(id=eid, type="disc", cx=float(element.get("cx")), cy=float(element.get("cy")),
                                  r=float(element.get("r")), colour=role("fill")))
            elif tag == "path":
                match = ARC_PATH.match(element.get("d"))
                if not match:
                    raise GenerationError("%s: path %s is not one arc" % (screen["svg"], eid))
                x0, y0, r, _, _, x1, y1 = (float(v) for v in match.groups())
                cx, cy = 233.0, 233.0
                a0 = math.degrees(math.atan2(y0 - cy, x0 - cx)) % 360
                a1 = math.degrees(math.atan2(y1 - cy, x1 - cx)) % 360
                if a1 <= a0:
                    a1 += 360
                prims.append(dict(id=eid, type="ring", cx=cx, cy=cy, r=r, width=float(element.get("stroke-width")),
                                  a0=round(a0, 3), a1=round(a1, 3), colour=role("stroke")))
            elif tag == "line":
                prims.append(dict(id=eid, type="line", x0=float(element.get("x1")), y0=float(element.get("y1")),
                                  x1=float(element.get("x2")), y1=float(element.get("y2")),
                                  width=float(element.get("stroke-width")), colour=role("stroke")))
            elif tag == "text":
                if element.get("text-anchor") != "middle":
                    raise GenerationError("%s: text %s is not centred" % (screen["svg"], eid))
                prims.append(dict(id=eid, type="text", x=float(element.get("x")), baseline=float(element.get("y")),
                                  size=int(element.get("font-size")), text=element.text or "", colour=role("fill")))
            else:
                raise GenerationError("%s: element %s is not drawn by the firmware" % (screen["svg"], tag))
        screens.append(dict(name=name, prims=prims, motion=screen.get("motion", "")))
    return dict(colours=colours, font_sizes=meta["font"]["sizes_px"], screens=screens)


# ---------------------------------------------------------------------------- the model

def build_model(src):
    styles = src["styles"]
    font_numbers = src["font_numbers"]
    blends = {}
    value_fonts = {}
    parts = []
    shows = []
    for style in styles:
        sid = style["style_id"]
        for pal in style["palettes"]:
            where = "%s/%s" % (sid, pal["palette_id"])
            for name, b in pal.get("blends", {}).items():
                rule = parse_blend_rule(b["of"], where + " blend " + name)
                if name in blends and blends[name]["text"] != rule["text"]:
                    raise GenerationError("%s: blend %s is %r here and %r elsewhere" % (where, name, rule["text"], blends[name]["text"]))
                blends.setdefault(name, rule)
            fid = pal["font_id"]
            number = font_numbers.get("VALUE_FONT_" + fid.upper())
            if number is None:
                raise GenerationError("%s: font %s has no ValueFont value" % (where, fid))
            scale = float(pal["value_scale"])
            if fid in value_fonts and value_fonts[fid]["scale"] != scale:
                # A bundle carries the font, not the palette, so the scale must follow the font.
                raise GenerationError("%s: font %s has value_scale %s here and %s elsewhere" % (where, fid, scale, value_fonts[fid]["scale"]))
            value_fonts.setdefault(fid, dict(id=fid, number=number, scale=scale))
    blend_names = sorted(blends)
    model = dict(blend_names=blend_names, blends=blends,
                 value_fonts=sorted(value_fonts.values(), key=lambda f: f["number"]),
                 styles=[], units=src["units"], system=src["system"])

    # The geometry schema of each kind, from every style's geometry.
    kind_schemas = {}
    for kind in KINDS:
        geos = [s["kinds"][kind]["geometry"] for s in styles]
        node = derive(geos, "geometry", kind + ".geometry")
        defs = []
        struct_defs(node, pascal(kind) + "Geometry", defs)
        kind_schemas[kind] = dict(node=node, defs=defs)
    model["kind_schemas"] = kind_schemas

    for style in styles:
        sid = style["style_id"]
        entry = dict(id=sid, number=style["_number"], name=style.get("name", sid), palettes=[], kinds={})
        for pal in style["palettes"]:
            where = "%s/%s" % (sid, pal["palette_id"])
            roles = []
            for role in ROLES:
                if role not in pal["roles"]:
                    raise GenerationError("%s: role %s is missing" % (where, role))
                roles.append(colour(pal["roles"][role], "%s %s" % (where, role)))
            pal_blends = {}
            for name, b in pal.get("blends", {}).items():
                value = colour(b, "%s blend %s" % (where, name))
                rule = blends[name]
                expected = blend888(roles[ROLES.index(rule["top"])], roles[ROLES.index(rule["base"])], rule["alpha"])
                if expected != value:
                    raise GenerationError("%s: blend %s is #%06X, but %s is #%06X" % (where, name, value, rule["text"], expected))
                pal_blends[name] = value
            if pal.get("face") not in ("dark", "light"):
                raise GenerationError("%s: face %r" % (where, pal.get("face")))
            entry["palettes"].append(dict(id=pal["palette_id"], face=pal["face"], single_hue=bool(pal.get("single_hue")),
                                          font=pal["font_id"], font_number=value_fonts[pal["font_id"]]["number"],
                                          value_scale=float(pal["value_scale"]), roles=roles, blends=pal_blends))
        if entry["palettes"][0]["face"] != "dark":
            raise GenerationError("%s: the first palette must be dark (docs/18)" % sid)

        t = style["type"]
        match = re.search(r"baseline = centre \+ ([\d.]+) x font size", t.get("text_baseline", ""))
        if not match:
            raise GenerationError("%s: type.text_baseline has no 'centre + N x font size'" % sid)
        numerals = t.get("numeral_font")
        entry["type"] = dict(value_steps=t["value_font"]["steps_px"], label_steps=t["label_font"]["steps_px"],
                             unit_steps=t["unit_font"]["steps_px"], value_glyphs=t["value_font"]["glyphs"],
                             numeral_steps=numerals["steps_px"] if numerals else [],
                             baseline_of_size=float(match.group(1)), rule=t["value_font"].get("rule", ""))
        if numerals:
            # The numerals are drawn from the value face's subset, so every glyph they use must be in it.
            if numerals.get("source") != t["value_font"]["source"]:
                raise GenerationError("%s: type.numeral_font's source %r is not the value font's" % (sid, numerals.get("source")))
            missing = sorted(set(numerals.get("glyphs", "")) - set(t["value_font"]["glyphs"]))
            if missing:
                raise GenerationError("%s: type.numeral_font's glyphs %r are not in the value font's subset" % (sid, "".join(missing)))
            if not 0 < len(numerals["steps_px"]) <= 4:
                raise GenerationError("%s: type.numeral_font has %d steps, 1 to 4 fit" % (sid, len(numerals["steps_px"])))
        for name in ("value_steps", "label_steps", "unit_steps", "numeral_steps"):
            steps = entry["type"][name]
            if sorted(steps, reverse=True) != steps:
                raise GenerationError("%s: type %s must be in descending order" % (sid, name))

        for kind in KINDS:
            kd = style["kinds"][kind]
            where = "%s.%s" % (sid, kind)
            steps = []
            for d in kd["draw_order"]:
                rule = parse_colour_rule(d["color"], blends, where + " " + d["part"])
                for part in part_names(d["part"], where):
                    if part not in parts:
                        parts.append(part)
                    steps.append(dict(part=part, rule=rule))
            sizes = []
            for st in kd["size_steps"]:
                if "min_bounds_px" in st:
                    basis, minimum = "BOUNDS", st["min_bounds_px"]
                elif "min_height_px" in st:
                    basis, minimum = "HEIGHT", st["min_height_px"]
                else:
                    raise GenerationError("%s: a size step has no min_bounds_px or min_height_px" % where)
                for s in st["show"]:
                    if s not in shows:
                        shows.append(s)
                sizes.append(dict(basis=basis, min=int(minimum), show=list(st["show"])))
            if [s["min"] for s in sizes] != sorted([s["min"] for s in sizes], reverse=True):
                raise GenerationError("%s: size steps must be in descending order" % where)
            shapes = {}
            cs = kd["content_shape"]
            variants = sorted(cs) if isinstance(cs, dict) else ["0"]
            for v in variants:
                shapes[int(v)] = [shape_entry(s, where) for s in (cs[v] if isinstance(cs, dict) else cs)]
            level_bar = [shape_entry(s, where) for s in kd.get("content_shape_with_level_bar", [])]
            entry["kinds"][kind] = dict(geometry=kd["geometry"], draw_order=steps, size_steps=sizes,
                                        content_shapes=shapes, level_bar_shapes=level_bar,
                                        ratio_of_s=kd.get("ratio_base", "").startswith("S ="),
                                        ref_size=int(kd.get("ref_size_px", 466)))
        states = style["states"]
        changes = " ".join(states["warning"]["changes"])
        match = re.search(r"blinks at (\d+(?:\.\d+)?) Hz for (\d+(?:\.\d+)?) s", changes)
        if not match:
            raise GenerationError("%s: states.warning has no 'blinks at N Hz for N s'" % sid)
        hysteresis = re.search(r"inside by (\d+(?:\.\d+)?)% of the span", states["warning"]["trigger"])
        if not hysteresis:
            raise GenerationError("%s: states.warning.trigger has no hysteresis" % sid)
        entry["warning"] = dict(blink_hz=float(match.group(1)), blink_ms=int(float(match.group(2)) * 1000),
                                hysteresis=float(hysteresis.group(1)) / 100.0)
        entry["easing_ms"] = int(style["motion"]["indicator_easing_ms"])
        ov = style["overlays"]
        badge, notice = ov["degraded_badge"], ov["built_in_layout_notice"]
        for r in (badge["fill_role"], badge["mark_role"], notice["color_role"]):
            if r not in ROLES:
                raise GenerationError("%s: overlay role %r" % (sid, r))
        entry["overlays"] = dict(badge=badge, notice=notice)
        model["styles"].append(entry)
    model["parts"] = parts
    model["shows"] = shows
    return model


def shape_entry(s, where):
    if s.get("shape") not in SHAPES:
        raise GenerationError("%s: content shape %r" % (where, s.get("shape")))
    return dict(shape=s["shape"], of_s=s.get("of") == "S", cx=s.get("cx", 0.0), cy=s.get("cy", 0.0), r=s.get("r", 0.0),
                x=s.get("x", 0.0), y=s.get("y", 0.0), w=s.get("w", 0.0), h=s.get("h", 0.0), when=s.get("when", ""))


# ---------------------------------------------------------------------------- C++

def upper_id(text):
    return re.sub(r"[^A-Za-z0-9]+", "_", text).strip("_").upper()


def source_cpp(source):
    kind, name = source if source else (None, None)
    if kind is None:
        return "{SourceKind::NONE, 0}"
    if kind == "role":
        return "{SourceKind::ROLE, %d}" % ROLES.index(name)
    if kind == "blend":
        return "{SourceKind::BLEND, %d}" % MODEL_BLENDS.index(name)
    return "{SourceKind::GLOW, 0}"


MODEL_BLENDS = []


def show_mask(shows, model):
    mask = 0
    for s in shows:
        mask |= 1 << model["shows"].index(s)
    return mask


def emit_cpp(model):
    global MODEL_BLENDS
    MODEL_BLENDS = model["blend_names"]
    o = []
    w = o.append
    w("// Generated by %s. Do not edit." % GENERATOR)
    w("// Sources: schema/gauge_styles/index.json, schema/gauge_styles/*/style.json,")
    w("// schema/gauge_styles/_system/, schema/gauge_catalogue/types.json and schema/display.proto.")
    w("//")
    w("// The compiled Gauge styles (D-100, docs/18-gauge-styles.md). Every number here is a ratio of")
    w("// a widget's bounds or a pixel size at the 466 px reference, exactly as style.json gives it;")
    w("// UNSET (NaN) is a field a style does not have. Style, value font and unit numbers are")
    w("// display.proto's GaugeStyle, ValueFont and DisplayUnit values.")
    w("")
    w("#pragma once")
    w("")
    w("#include <cstddef>")
    w("#include <cstdint>")
    w("#include <limits>")
    w("")
    w("namespace obduck {")
    w("namespace gauge_styles {")
    w("")
    w("constexpr float UNSET = std::numeric_limits<float>::quiet_NaN();")
    w("")
    w("// The seven colour roles, in a bundle's order.")
    w("enum class Role : uint8_t {")
    for i, r in enumerate(ROLES):
        w("    %s = %d," % (r.upper(), i))
    w("};")
    w("constexpr std::size_t ROLE_COUNT = %d;" % len(ROLES))
    w("")
    w("// Every blended colour any style lists, as one colour over another at an opacity.")
    w("enum class Blend : uint8_t {")
    for i, b in enumerate(model["blend_names"]):
        w("    %s = %d," % (b.upper(), i))
    w("};")
    w("constexpr std::size_t BLEND_COUNT = %d;" % len(model["blend_names"]))
    w("")
    w("struct BlendRule {")
    w("    Role top;")
    w("    Role base;")
    w("    // The top colour's opacity: each channel is round(top x alpha + base x (1 - alpha)).")
    w("    float alpha;")
    w("};")
    w("")
    w("constexpr BlendRule BLEND_RULES[BLEND_COUNT] = {")
    for b in model["blend_names"]:
        rule = model["blends"][b]
        w("    {Role::%s, Role::%s, %sf},  // %s: %s" % (rule["top"].upper(), rule["base"].upper(), fmt_float(rule["alpha"]), b, rule["text"]))
    w("};")
    w("")
    w("struct Color {")
    w("    uint16_t rgb565;")
    w("    uint32_t rgb888;")
    w("};")
    w("")
    for enum_name, members in ENUM_FIELDS.values():
        w("enum class %s : uint8_t {" % enum_name)
        for i, m in enumerate(members):
            w("    %s = %d," % (m.upper(), i))
        w("};")
        w("")
    w("enum class Shape : uint8_t {")
    for i, s in enumerate(SHAPES):
        w("    %s = %d," % (s.upper(), i))
    w("};")
    w("")
    w("// A part of a kind, as its draw order names it. A numbered part (ring_1..3, colN_track) is one")
    w("// part for every instance.")
    w("enum class Part : uint8_t {")
    for i, p in enumerate(model["parts"]):
        w("    %s = %d," % (p.upper(), i))
    w("};")
    w("constexpr std::size_t PART_COUNT = %d;" % len(model["parts"]))
    w("")
    w("// What a size step shows, as bits of SizeStep::show.")
    for i, s in enumerate(model["shows"]):
        w("constexpr uint32_t SHOW_%s = 1u << %d;" % (s.upper(), i))
    w("")
    w("enum class SourceKind : uint8_t {")
    w("    NONE = 0,")
    w("    // index is a Role.")
    w("    ROLE = 1,")
    w("    // index is a Blend.")
    w("    BLEND = 2,")
    w("    // The glow layer's blend of the indicator's own colour over background.")
    w("    GLOW = 3,")
    w("};")
    w("")
    w("struct ColorSource {")
    w("    SourceKind kind;")
    w("    uint8_t index;")
    w("};")
    w("")
    w("// A draw-order colour: the base colour, and what replaces it in the warning state, for")
    w("// no_data, when the part is off or not the highest (alternate), and when blocked.")
    w("struct ColorRule {")
    w("    ColorSource base;")
    w("    ColorSource warning;")
    w("    ColorSource no_data;")
    w("    ColorSource alternate;")
    w("    ColorSource blocked;")
    w("    bool dashed;")
    w("};")
    w("")
    w("struct DrawStep {")
    w("    Part part;")
    w("    ColorRule color;")
    w("};")
    w("")
    w("enum class SizeBasis : uint8_t {")
    w("    // min(width, height).")
    w("    BOUNDS = 0,")
    w("    // The widget's height.")
    w("    HEIGHT = 1,")
    w("};")
    w("")
    w("// The parts a widget shows from min_px up. Steps are in descending order of min_px; a widget")
    w("// smaller than the last step shows the last step's parts.")
    w("struct SizeStep {")
    w("    SizeBasis basis;")
    w("    uint16_t min_px;")
    w("    uint32_t show;")
    w("};")
    w("")
    w("// A content shape, as ratios of the bounds (of S = min(width, height), centred, when of_s).")
    w("struct ContentShape {")
    w("    Shape shape;")
    w("    bool of_s;")
    w("    float cx;")
    w("    float cy;")
    w("    float r;")
    w("    float x;")
    w("    float y;")
    w("    float w;")
    w("    float h;")
    w("    // Empty, or the condition the shape applies under, as style.json words it.")
    w("    const char* when;")
    w("};")
    w("")
    w("// ---- Geometry, one struct per kind. Fields are style.json's names. A list carries its length")
    w("// in <name>_count; a block only some styles have carries `present`.")
    for kind in KINDS:
        for cname, node in model["kind_schemas"][kind]["defs"]:
            w("")
            w("struct %s {" % cname)
            for field, child in node["fields"]:
                ctype, suffix = cpp_type(child)
                w("    %s %s%s;" % (ctype, field, suffix))
                if child["t"] == "list":
                    w("    uint8_t %s_count;" % field)
            if node["optional"]:
                w("    bool present;")
            w("};")
    w("")
    w("struct KindTables {")
    w("    // True when ratios are of S = min(width, height), centred in the bounds.")
    w("    bool ratio_of_s;")
    w("    uint16_t ref_size_px;")
    w("    const DrawStep* draw_order;")
    w("    uint8_t draw_order_count;")
    w("    const SizeStep* size_steps;")
    w("    uint8_t size_step_count;")
    w("    // Per variant; a kind without variants has variant 0 only.")
    w("    const ContentShape* content_shapes[2];")
    w("    uint8_t content_shape_count[2];")
    w("    // number with show_level_bar.")
    w("    const ContentShape* level_bar_shapes;")
    w("    uint8_t level_bar_shape_count;")
    w("};")
    w("")
    w("struct Palette {")
    w("    const char* palette_id;")
    w("    bool light_face;")
    w("    bool single_hue;")
    w("    // display.proto's ValueFont.")
    w("    uint8_t value_font;")
    w("    float value_scale;")
    w("    Color roles[ROLE_COUNT];")
    w("    // Each listed blend, and whether this palette lists it.")
    w("    Color blends[BLEND_COUNT];")
    w("    bool has_blend[BLEND_COUNT];")
    w("};")
    w("")
    w("struct TypeSteps {")
    w("    // Value font sizes, descending: a widget takes the largest not above its target height,")
    w("    // the smallest when none fits.")
    w("    uint16_t value_px[4];")
    w("    uint8_t value_count;")
    w("    uint16_t label_px[4];")
    w("    uint8_t label_count;")
    w("    uint16_t unit_px[4];")
    w("    uint8_t unit_count;")
    w("    // needle_dial's numerals, drawn in the value face (D-106); none in a style without them.")
    w("    uint16_t numeral_px[4];")
    w("    uint8_t numeral_count;")
    w("    // Value text baseline = centre + this x font size.")
    w("    float baseline_of_size;")
    w("    const char* value_glyphs;")
    w("};")
    w("")
    w("struct DegradedBadge {")
    w("    float cx;")
    w("    float cy;")
    w("    float r;")
    w("    Role fill;")
    w("    const char* mark;")
    w("    uint16_t mark_font_px;")
    w("    Role mark_role;")
    w("    int16_t zone[4];")
    w("};")
    w("")
    w("struct BuiltInNotice {")
    w("    const char* text;")
    w("    float cx;")
    w("    float baseline_y;")
    w("    uint16_t font_px;")
    w("    Role color;")
    w("    int16_t zone[4];")
    w("};")
    w("")
    w("struct WarningTiming {")
    w("    float blink_hz;")
    w("    uint32_t blink_ms;")
    w("    // Of the scale span.")
    w("    float hysteresis;")
    w("};")
    w("")
    w("struct StyleTables {")
    w("    // display.proto's GaugeStyle.")
    w("    uint8_t style;")
    w("    const char* style_id;")
    w("    const Palette* palettes;")
    w("    uint8_t palette_count;")
    w("    TypeSteps type;")
    w("    DegradedBadge degraded_badge;")
    w("    BuiltInNotice built_in_notice;")
    w("    WarningTiming warning;")
    w("    uint16_t indicator_easing_ms;")
    for kind in KINDS:
        w("    KindTables %s;" % kind)
    for kind in KINDS:
        w("    %s %s_geometry;" % (model["kind_schemas"][kind]["node"]["cname"], kind))
    w("};")
    w("")

    # Data.
    for style in model["styles"]:
        sid = upper_id(style["id"])
        w("// ---- %s" % style["id"])
        w("")
        w("constexpr Palette %s_PALETTES[] = {" % sid)
        for pal in style["palettes"]:
            roles = ", ".join("{0x%04X, 0x%06X}" % (rgb565_of(c), c) for c in pal["roles"])
            blends = ", ".join("{0x%04X, 0x%06X}" % (rgb565_of(pal["blends"][b]), pal["blends"][b]) if b in pal["blends"] else "{0, 0}" for b in model["blend_names"])
            has = ", ".join("true" if b in pal["blends"] else "false" for b in model["blend_names"])
            w("    {%s, %s, %s, %d, %sf," % (cpp_string(pal["id"]), "true" if pal["face"] == "light" else "false",
                                            "true" if pal["single_hue"] else "false", pal["font_number"], fmt_float(pal["value_scale"])))
            w("     {%s}," % roles)
            w("     {%s}," % blends)
            w("     {%s}}," % has)
        w("};")
        w("")
        for kind in KINDS:
            k = style["kinds"][kind]
            prefix = "%s_%s" % (sid, kind.upper())
            w("constexpr DrawStep %s_DRAW_ORDER[] = {" % prefix)
            for step in k["draw_order"]:
                r = step["rule"]
                w("    {Part::%s, {%s, %s, %s, %s, %s, %s}}," % (step["part"].upper(), source_cpp(r["base"]), source_cpp(r["warning"]),
                                                           source_cpp(r["no_data"]), source_cpp(r["alternate"]), source_cpp(r["blocked"]),
                                                           "true" if r["dashed"] else "false"))
            w("};")
            w("constexpr SizeStep %s_SIZE_STEPS[] = {" % prefix)
            for s in k["size_steps"]:
                w("    {SizeBasis::%s, %d, 0x%Xu},  // %s" % (s["basis"], s["min"], show_mask(s["show"], model), ", ".join(s["show"])))
            w("};")
            for v, shapes in sorted(k["content_shapes"].items()):
                w("constexpr ContentShape %s_SHAPES_%d[] = {" % (prefix, v))
                for s in shapes:
                    w("    " + shape_cpp(s) + ",")
                w("};")
            if k["level_bar_shapes"]:
                w("constexpr ContentShape %s_LEVEL_BAR_SHAPES[] = {" % prefix)
                for s in k["level_bar_shapes"]:
                    w("    " + shape_cpp(s) + ",")
                w("};")
            w("")
    w("constexpr StyleTables STYLES[] = {")
    for style in model["styles"]:
        sid = upper_id(style["id"])
        t = style["type"]
        w("    {")
        w("        %d, %s, %s_PALETTES, %d," % (style["number"], cpp_string(style["id"]), sid, len(style["palettes"])))
        w("        {{%s}, %d, {%s}, %d, {%s}, %d, {%s}, %d, %sf, %s}," % (
            ", ".join(str(v) for v in t["value_steps"]), len(t["value_steps"]),
            ", ".join(str(v) for v in t["label_steps"]), len(t["label_steps"]),
            ", ".join(str(v) for v in t["unit_steps"]), len(t["unit_steps"]),
            ", ".join(str(v) for v in t["numeral_steps"]), len(t["numeral_steps"]),
            fmt_float(t["baseline_of_size"]), cpp_string(t["value_glyphs"])))
        b = style["overlays"]["badge"]
        n = style["overlays"]["notice"]
        w("        {%sf, %sf, %sf, Role::%s, %s, %d, Role::%s, {%s}}," % (
            fmt_float(b["cx"]), fmt_float(b["cy"]), fmt_float(b["r"]), b["fill_role"].upper(), cpp_string(b["mark"]),
            b["mark_font_px"], b["mark_role"].upper(), ", ".join(str(v) for v in b["zone"])))
        w("        {%s, %sf, %sf, %d, Role::%s, {%s}}," % (
            cpp_string(n["text"]), fmt_float(n["cx"]), fmt_float(n["baseline_y"]), n["font_px"], n["color_role"].upper(),
            ", ".join(str(v) for v in n["zone"])))
        wt = style["warning"]
        w("        {%sf, %d, %sf}," % (fmt_float(wt["blink_hz"]), wt["blink_ms"], fmt_float(wt["hysteresis"])))
        w("        %d," % style["easing_ms"])
        for kind in KINDS:
            k = style["kinds"][kind]
            prefix = "%s_%s" % (sid, kind.upper())
            shapes = k["content_shapes"]
            s0 = "%s_SHAPES_0" % prefix if 0 in shapes else "nullptr"
            s1 = "%s_SHAPES_1" % prefix if 1 in shapes else "nullptr"
            c0 = len(shapes.get(0, []))
            c1 = len(shapes.get(1, []))
            lb = "%s_LEVEL_BAR_SHAPES" % prefix if k["level_bar_shapes"] else "nullptr"
            w("        {%s, %d, %s_DRAW_ORDER, %d, %s_SIZE_STEPS, %d, {%s, %s}, {%d, %d}, %s, %d},  // %s" % (
                "true" if k["ratio_of_s"] else "false", k["ref_size"], prefix, len(k["draw_order"]), prefix,
                len(k["size_steps"]), s0, s1, c0, c1, lb, len(k["level_bar_shapes"]), kind))
        for kind in KINDS:
            node = model["kind_schemas"][kind]["node"]
            w("        %s,  // %s geometry" % (geometry_cpp(node, style["kinds"][kind]["geometry"]), kind))
        w("    },")
    w("};")
    w("constexpr std::size_t STYLE_COUNT = %d;" % len(model["styles"]))
    w("")
    w("// The style tables for display.proto's GaugeStyle `style`, or nullptr.")
    w("constexpr const StyleTables* style_tables(uint8_t style) {")
    w("    for (std::size_t index = 0; index < STYLE_COUNT; index++) {")
    w("        if (STYLES[index].style == style) {")
    w("            return &STYLES[index];")
    w("        }")
    w("    }")
    w("    return nullptr;")
    w("}")
    w("")
    w("// ---- Value fonts: display.proto's ValueFont, its font_id and its value_scale. The scale is")
    w("// the palettes', which agree for every font; a bundle carries the font, not the palette.")
    w("struct ValueFontInfo {")
    w("    uint8_t value_font;")
    w("    const char* font_id;")
    w("    float value_scale;")
    w("};")
    w("")
    w("constexpr ValueFontInfo VALUE_FONTS[] = {")
    for f in model["value_fonts"]:
        w("    {%d, %s, %sf}," % (f["number"], cpp_string(f["id"]), fmt_float(f["scale"])))
    w("};")
    w("constexpr std::size_t VALUE_FONT_COUNT = %d;" % len(model["value_fonts"]))
    w("")
    w("constexpr const ValueFontInfo* value_font_info(uint8_t value_font) {")
    w("    for (std::size_t index = 0; index < VALUE_FONT_COUNT; index++) {")
    w("        if (VALUE_FONTS[index].value_font == value_font) {")
    w("            return &VALUE_FONTS[index];")
    w("        }")
    w("    }")
    w("    return nullptr;")
    w("}")
    w("")
    w("// ---- Unit text, from schema/gauge_catalogue/types.json: display.proto's DisplayUnit to UTF-8.")
    w("struct UnitText {")
    w("    uint8_t display_unit;")
    w("    const char* unit_id;")
    w("    const char* text;")
    w("};")
    w("")
    w("constexpr UnitText UNIT_TEXTS[] = {")
    for u in model["units"]:
        w("    {%d, %s, %s}," % (u["number"], cpp_string(u["id"]), cpp_string(u["text"])))
    w("};")
    w("constexpr std::size_t UNIT_TEXT_COUNT = %d;" % len(model["units"]))
    w("")
    w("// The unit's text, or \"\" for a unit the table does not have (DISPLAY_UNIT_UNSPECIFIED).")
    w("constexpr const char* unit_text(uint8_t display_unit) {")
    w("    for (std::size_t index = 0; index < UNIT_TEXT_COUNT; index++) {")
    w("        if (UNIT_TEXTS[index].display_unit == display_unit) {")
    w("            return UNIT_TEXTS[index].text;")
    w("        }")
    w("    }")
    w("    return \"\";")
    w("}")
    w("")
    emit_system_cpp(model["system"], w)
    w("}  // namespace gauge_styles")
    w("}  // namespace obduck")
    return "\n".join(o) + "\n"


def shape_cpp(s):
    return "{Shape::%s, %s, %sf, %sf, %sf, %sf, %sf, %sf, %sf, %s}" % (
        s["shape"].upper(), "true" if s["of_s"] else "false", fmt_float(s["cx"]), fmt_float(s["cy"]), fmt_float(s["r"]),
        fmt_float(s["x"]), fmt_float(s["y"]), fmt_float(s["w"]), fmt_float(s["h"]), cpp_string(s["when"]))


def geometry_cpp(node, value):
    """A geometry aggregate, with each list's _count after it."""
    t = node["t"]
    if t == "struct":
        if value is MISSING:
            return "{}"
        parts = []
        for field, child in node["fields"]:
            v = value.get(field, MISSING)
            parts.append(geometry_cpp(child, v))
            if child["t"] == "list":
                parts.append("%d" % (0 if v is MISSING else len(v)))
        if node["optional"]:
            parts.append("true")
        return "{" + ", ".join(parts) + "}"
    if t == "indexed":
        if value is MISSING:
            return "{}"
        return "{" + ", ".join(geometry_cpp(node["element"], value.get(str(i), MISSING)) for i in range(node["length"])) + "}"
    if t == "list":
        if value is MISSING:
            return "{}"
        return "{" + ", ".join(geometry_cpp(node["element"], v) for v in value) + "}"
    return cpp_value(node, value, 0)


def emit_system_cpp(system, w):
    w("// ---- The three system screens (schema/gauge_styles/_system/), drawn once, in any style.")
    w("enum class SystemColor : uint8_t {")
    names = list(system["colours"])
    for i, n in enumerate(names):
        w("    %s = %d," % (n.upper(), i))
    w("};")
    w("")
    w("constexpr Color SYSTEM_COLORS[] = {")
    for n in names:
        c = system["colours"][n]
        w("    {0x%04X, 0x%06X},  // %s" % (rgb565_of(c), c, n))
    w("};")
    w("")
    w("enum class SystemPrimitiveType : uint8_t {")
    w("    // An arc from a0 to a1 degrees (0 = 3 o'clock, clockwise), `width` wide, centred on r.")
    w("    RING = 0,")
    w("    DISC = 1,")
    w("    LINE = 2,")
    w("    // Centred on x, with its baseline at y0.")
    w("    TEXT = 3,")
    w("};")
    w("")
    w("struct SystemPrimitive {")
    w("    const char* id;")
    w("    SystemPrimitiveType type;")
    w("    SystemColor color;")
    w("    float x0;")
    w("    float y0;")
    w("    float x1;")
    w("    float y1;")
    w("    float r;")
    w("    float width;")
    w("    float a0;")
    w("    float a1;")
    w("    uint16_t font_px;")
    w("    const char* text;")
    w("};")
    w("")
    w("struct SystemScreen {")
    w("    const char* name;")
    w("    const SystemPrimitive* primitives;")
    w("    uint8_t primitive_count;")
    w("    const char* motion;")
    w("};")
    w("")
    for s in system["screens"]:
        w("constexpr SystemPrimitive SYSTEM_%s[] = {" % s["name"].upper())
        for p in s["prims"]:
            c = "SystemColor::%s" % p["colour"].upper()
            if p["type"] == "ring":
                w("    {%s, SystemPrimitiveType::RING, %s, %sf, %sf, 0.0f, 0.0f, %sf, %sf, %sf, %sf, 0, nullptr}," % (
                    cpp_string(p["id"]), c, fmt_float(p["cx"]), fmt_float(p["cy"]), fmt_float(p["r"]), fmt_float(p["width"]),
                    fmt_float(p["a0"]), fmt_float(p["a1"])))
            elif p["type"] == "disc":
                w("    {%s, SystemPrimitiveType::DISC, %s, %sf, %sf, 0.0f, 0.0f, %sf, 0.0f, 0.0f, 0.0f, 0, nullptr}," % (
                    cpp_string(p["id"]), c, fmt_float(p["cx"]), fmt_float(p["cy"]), fmt_float(p["r"])))
            elif p["type"] == "line":
                w("    {%s, SystemPrimitiveType::LINE, %s, %sf, %sf, %sf, %sf, 0.0f, %sf, 0.0f, 0.0f, 0, nullptr}," % (
                    cpp_string(p["id"]), c, fmt_float(p["x0"]), fmt_float(p["y0"]), fmt_float(p["x1"]), fmt_float(p["y1"]),
                    fmt_float(p["width"])))
            else:
                w("    {%s, SystemPrimitiveType::TEXT, %s, %sf, %sf, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, %d, %s}," % (
                    cpp_string(p["id"]), c, fmt_float(p["x"]), fmt_float(p["baseline"]), p["size"], cpp_string(p["text"])))
        w("};")
    w("")
    w("enum class SystemScreenId : uint8_t {")
    for i, s in enumerate(system["screens"]):
        w("    %s = %d," % (s["name"].upper(), i))
    w("};")
    w("")
    w("constexpr SystemScreen SYSTEM_SCREENS[] = {")
    for s in system["screens"]:
        w("    {%s, SYSTEM_%s, %d, %s}," % (cpp_string(s["name"]), s["name"].upper(), len(s["prims"]), cpp_string(s["motion"])))
    w("};")
    w("constexpr std::size_t SYSTEM_SCREEN_COUNT = %d;" % len(system["screens"]))
    w("")


# ---------------------------------------------------------------------------- TypeScript

def source_ts(source):
    if not source:
        return "null"
    kind, name = source
    if kind == "glow":
        return '{ kind: "glow" }'
    return '{ kind: "%s", name: "%s" }' % (kind, name)


def emit_ts(model):
    o = []
    w = o.append
    w("// Generated by %s. Do not edit." % GENERATOR)
    w("// Sources: schema/gauge_styles/index.json, schema/gauge_styles/*/style.json,")
    w("// schema/gauge_styles/_system/, schema/gauge_catalogue/types.json and schema/display.proto.")
    w("//")
    w("// The compiled Gauge styles (D-100, docs/18-gauge-styles.md), the same tables the firmware")
    w("// draws from (schema/generated/%s). Ratios are of a widget's bounds; null is a" % HPP_NAME)
    w("// field a style does not have. Style, value font and unit numbers are display.proto's.")
    w("")
    w("export type Role = %s;" % " | ".join('"%s"' % r for r in ROLES))
    w("export const ROLES: readonly Role[] = [%s];" % ", ".join('"%s"' % r for r in ROLES))
    w("export type BlendName = %s;" % " | ".join('"%s"' % b for b in model["blend_names"]))
    for enum_name, members in ENUM_FIELDS.values():
        w("export type %s = %s;" % (enum_name, " | ".join('"%s"' % m for m in members)))
    w("export type Part = %s;" % " | ".join('"%s"' % p for p in model["parts"]))
    w("export type Show = %s;" % " | ".join('"%s"' % s for s in model["shows"]))
    w("export type KindName = %s;" % " | ".join('"%s"' % k for k in KINDS))
    w("")
    w("export interface BlendRule {")
    w("    top: Role;")
    w("    base: Role;")
    w("    /** The top colour's opacity: each channel is round(top x alpha + base x (1 - alpha)). */")
    w("    alpha: number;")
    w("}")
    w("")
    w("export const BLEND_RULES: Readonly<Record<BlendName, BlendRule>> = {")
    for b in model["blend_names"]:
        r = model["blends"][b]
        w('    %s: { top: "%s", base: "%s", alpha: %s },' % (b, r["top"], r["base"], ts_num(r["alpha"])))
    w("};")
    w("")
    w("export interface Color {")
    w("    hex: string;")
    w("    rgb565: number;")
    w("    rgb888: number;")
    w("}")
    w("")
    w("export type ColorSource = { kind: \"role\"; name: Role } | { kind: \"blend\"; name: BlendName } | { kind: \"glow\" };")
    w("")
    w("export interface ColorRule {")
    w("    base: ColorSource;")
    w("    warning: ColorSource | null;")
    w("    no_data: ColorSource | null;")
    w("    alternate: ColorSource | null;")
    w("    blocked: ColorSource | null;")
    w("    dashed: boolean;")
    w("}")
    w("")
    w("export interface DrawStep {")
    w("    part: Part;")
    w("    color: ColorRule;")
    w("}")
    w("")
    w("export interface SizeStep {")
    w("    basis: \"bounds\" | \"height\";")
    w("    min_px: number;")
    w("    show: readonly Show[];")
    w("}")
    w("")
    w("export interface ContentShape {")
    w("    shape: \"circle\" | \"rect\";")
    w("    of_s: boolean;")
    w("    cx: number;")
    w("    cy: number;")
    w("    r: number;")
    w("    x: number;")
    w("    y: number;")
    w("    w: number;")
    w("    h: number;")
    w("    when: string;")
    w("}")
    for kind in KINDS:
        for cname, node in model["kind_schemas"][kind]["defs"]:
            w("")
            w("export interface %s {" % cname)
            for field, child in node["fields"]:
                w("    %s: %s;" % (field, ts_type(child)))
            w("}")
    w("")
    w("export interface KindTables<G> {")
    w("    ratio_of_s: boolean;")
    w("    ref_size_px: number;")
    w("    geometry: G;")
    w("    draw_order: readonly DrawStep[];")
    w("    size_steps: readonly SizeStep[];")
    w("    /** Per variant; a kind without variants has variant 0 only. */")
    w("    content_shapes: readonly (readonly ContentShape[])[];")
    w("    level_bar_shapes: readonly ContentShape[];")
    w("}")
    w("")
    w("export interface Palette {")
    w("    palette_id: string;")
    w("    light_face: boolean;")
    w("    single_hue: boolean;")
    w("    font_id: string;")
    w("    value_font: number;")
    w("    value_scale: number;")
    w("    roles: Readonly<Record<Role, Color>>;")
    w("    blends: Readonly<Partial<Record<BlendName, Color>>>;")
    w("}")
    w("")
    w("export interface StyleTables {")
    w("    /** display.proto's GaugeStyle. */")
    w("    style: number;")
    w("    style_id: string;")
    w("    name: string;")
    w("    palettes: readonly Palette[];")
    w("    /** numeral_px: needle_dial's numerals, drawn in the value face (D-106); empty in a style without them. */")
    w("    type: { value_px: readonly number[]; label_px: readonly number[]; unit_px: readonly number[]; numeral_px: readonly number[]; baseline_of_size: number; value_glyphs: string };")
    w("    degraded_badge: { cx: number; cy: number; r: number; fill: Role; mark: string; mark_font_px: number; mark_role: Role; zone: readonly number[] };")
    w("    built_in_notice: { text: string; cx: number; baseline_y: number; font_px: number; color: Role; zone: readonly number[] };")
    w("    warning: { blink_hz: number; blink_ms: number; hysteresis: number };")
    w("    indicator_easing_ms: number;")
    w("    kinds: {")
    for kind in KINDS:
        w("        %s: KindTables<%s>;" % (kind, model["kind_schemas"][kind]["node"]["cname"]))
    w("    };")
    w("}")
    w("")
    w("export const GAUGE_STYLES: readonly StyleTables[] = [")
    for style in model["styles"]:
        t = style["type"]
        w("    {")
        w("        style: %d," % style["number"])
        w("        style_id: %s," % json.dumps(style["id"]))
        w("        name: %s," % json.dumps(style["name"]))
        w("        palettes: [")
        for pal in style["palettes"]:
            roles = ", ".join("%s: %s" % (r, color_ts(c)) for r, c in zip(ROLES, pal["roles"]))
            blends = ", ".join("%s: %s" % (b, color_ts(pal["blends"][b])) for b in model["blend_names"] if b in pal["blends"])
            w("            {")
            w("                palette_id: %s," % json.dumps(pal["id"]))
            w("                light_face: %s," % ("true" if pal["face"] == "light" else "false"))
            w("                single_hue: %s," % ("true" if pal["single_hue"] else "false"))
            w("                font_id: %s," % json.dumps(pal["font"]))
            w("                value_font: %d," % pal["font_number"])
            w("                value_scale: %s," % ts_num(pal["value_scale"]))
            w("                roles: { %s }," % roles)
            w("                blends: { %s }," % blends)
            w("            },")
        w("        ],")
        w("        type: { value_px: %s, label_px: %s, unit_px: %s, numeral_px: %s, baseline_of_size: %s, value_glyphs: %s }," % (
            json.dumps(t["value_steps"]), json.dumps(t["label_steps"]), json.dumps(t["unit_steps"]), json.dumps(t["numeral_steps"]),
            ts_num(t["baseline_of_size"]),
            json.dumps(t["value_glyphs"])))
        b = style["overlays"]["badge"]
        n = style["overlays"]["notice"]
        w("        degraded_badge: { cx: %s, cy: %s, r: %s, fill: \"%s\", mark: %s, mark_font_px: %d, mark_role: \"%s\", zone: %s }," % (
            ts_num(b["cx"]), ts_num(b["cy"]), ts_num(b["r"]), b["fill_role"], json.dumps(b["mark"]), b["mark_font_px"], b["mark_role"],
            json.dumps(b["zone"])))
        w("        built_in_notice: { text: %s, cx: %s, baseline_y: %s, font_px: %d, color: \"%s\", zone: %s }," % (
            json.dumps(n["text"]), ts_num(n["cx"]), ts_num(n["baseline_y"]), n["font_px"], n["color_role"], json.dumps(n["zone"])))
        wt = style["warning"]
        w("        warning: { blink_hz: %s, blink_ms: %d, hysteresis: %s }," % (ts_num(wt["blink_hz"]), wt["blink_ms"], ts_num(wt["hysteresis"])))
        w("        indicator_easing_ms: %d," % style["easing_ms"])
        w("        kinds: {")
        for kind in KINDS:
            k = style["kinds"][kind]
            node = model["kind_schemas"][kind]["node"]
            w("            %s: {" % kind)
            w("                ratio_of_s: %s," % ("true" if k["ratio_of_s"] else "false"))
            w("                ref_size_px: %d," % k["ref_size"])
            w("                geometry: %s," % ts_value(node, k["geometry"]))
            w("                draw_order: [")
            for step in k["draw_order"]:
                r = step["rule"]
                w("                    { part: \"%s\", color: { base: %s, warning: %s, no_data: %s, alternate: %s, blocked: %s, dashed: %s } }," % (
                    step["part"], source_ts(r["base"]), source_ts(r["warning"]), source_ts(r["no_data"]), source_ts(r["alternate"]),
                    source_ts(r["blocked"]), "true" if r["dashed"] else "false"))
            w("                ],")
            w("                size_steps: [")
            for s in k["size_steps"]:
                w("                    { basis: \"%s\", min_px: %d, show: %s }," % (s["basis"].lower(), s["min"], json.dumps(s["show"])))
            w("                ],")
            shapes = k["content_shapes"]
            w("                content_shapes: [%s]," % ", ".join("[%s]" % ", ".join(shape_ts(s) for s in shapes[v]) for v in sorted(shapes)))
            w("                level_bar_shapes: [%s]," % ", ".join(shape_ts(s) for s in k["level_bar_shapes"]))
            w("            },")
        w("        },")
        w("    },")
    w("];")
    w("")
    w("export function styleTables(style: number): StyleTables | undefined {")
    w("    return GAUGE_STYLES.find((entry) => entry.style === style);")
    w("}")
    w("")
    w("export interface ValueFontInfo {")
    w("    value_font: number;")
    w("    font_id: string;")
    w("    value_scale: number;")
    w("}")
    w("")
    w("export const VALUE_FONTS: readonly ValueFontInfo[] = [")
    for f in model["value_fonts"]:
        w("    { value_font: %d, font_id: %s, value_scale: %s }," % (f["number"], json.dumps(f["id"]), ts_num(f["scale"])))
    w("];")
    w("")
    w("export interface UnitText {")
    w("    display_unit: number;")
    w("    unit_id: string;")
    w("    text: string;")
    w("}")
    w("")
    w("/** schema/gauge_catalogue/types.json's unit text, by display.proto's DisplayUnit. */")
    w("export const UNIT_TEXTS: readonly UnitText[] = [")
    for u in model["units"]:
        w("    { display_unit: %d, unit_id: %s, text: %s }," % (u["number"], json.dumps(u["id"]), json.dumps(u["text"])))
    w("];")
    w("")
    w("export function unitText(displayUnit: number): string {")
    w("    return UNIT_TEXTS.find((entry) => entry.display_unit === displayUnit)?.text ?? \"\";")
    w("}")
    w("")
    system = model["system"]
    w("export type SystemColor = %s;" % " | ".join('"%s"' % n for n in system["colours"]))
    w("")
    w("export const SYSTEM_COLORS: Readonly<Record<SystemColor, Color>> = {")
    for n, c in system["colours"].items():
        w("    %s: %s," % (n, color_ts(c)))
    w("};")
    w("")
    w("export type SystemPrimitive =")
    w("    | { id: string; type: \"ring\"; color: SystemColor; cx: number; cy: number; r: number; width: number; a0: number; a1: number }")
    w("    | { id: string; type: \"disc\"; color: SystemColor; cx: number; cy: number; r: number }")
    w("    | { id: string; type: \"line\"; color: SystemColor; x0: number; y0: number; x1: number; y1: number; width: number }")
    w("    | { id: string; type: \"text\"; color: SystemColor; x: number; baseline: number; font_px: number; text: string };")
    w("")
    w("export interface SystemScreen {")
    w("    name: string;")
    w("    primitives: readonly SystemPrimitive[];")
    w("    motion: string;")
    w("}")
    w("")
    w("export const SYSTEM_SCREENS: readonly SystemScreen[] = [")
    for s in system["screens"]:
        w("    {")
        w("        name: %s," % json.dumps(s["name"]))
        w("        primitives: [")
        for p in s["prims"]:
            if p["type"] == "ring":
                w("            { id: %s, type: \"ring\", color: \"%s\", cx: %s, cy: %s, r: %s, width: %s, a0: %s, a1: %s }," % (
                    json.dumps(p["id"]), p["colour"], ts_num(p["cx"]), ts_num(p["cy"]), ts_num(p["r"]), ts_num(p["width"]), ts_num(p["a0"]), ts_num(p["a1"])))
            elif p["type"] == "disc":
                w("            { id: %s, type: \"disc\", color: \"%s\", cx: %s, cy: %s, r: %s }," % (
                    json.dumps(p["id"]), p["colour"], ts_num(p["cx"]), ts_num(p["cy"]), ts_num(p["r"])))
            elif p["type"] == "line":
                w("            { id: %s, type: \"line\", color: \"%s\", x0: %s, y0: %s, x1: %s, y1: %s, width: %s }," % (
                    json.dumps(p["id"]), p["colour"], ts_num(p["x0"]), ts_num(p["y0"]), ts_num(p["x1"]), ts_num(p["y1"]), ts_num(p["width"])))
            else:
                w("            { id: %s, type: \"text\", color: \"%s\", x: %s, baseline: %s, font_px: %d, text: %s }," % (
                    json.dumps(p["id"]), p["colour"], ts_num(p["x"]), ts_num(p["baseline"]), p["size"], json.dumps(p["text"])))
        w("        ],")
        w("        motion: %s," % json.dumps(s["motion"]))
        w("    },")
    w("];")
    return "\n".join(o) + "\n"


def ts_num(value):
    text = fmt_float(value)
    if text is None:
        return "null"
    if "." in text and "e" not in text:
        text = text.rstrip("0").rstrip(".")
    return text


def color_ts(c):
    return '{ hex: "#%06X", rgb565: 0x%04X, rgb888: 0x%06X }' % (c, rgb565_of(c), c)


def shape_ts(s):
    return '{ shape: "%s", of_s: %s, cx: %s, cy: %s, r: %s, x: %s, y: %s, w: %s, h: %s, when: %s }' % (
        s["shape"], "true" if s["of_s"] else "false", ts_num(s["cx"]), ts_num(s["cy"]), ts_num(s["r"]), ts_num(s["x"]),
        ts_num(s["y"]), ts_num(s["w"]), ts_num(s["h"]), json.dumps(s["when"]))


# ---------------------------------------------------------------------------- main

def generate(schema_dir):
    model = build_model(read_sources(schema_dir))
    return {HPP_NAME: emit_cpp(model), TS_NAME: emit_ts(model)}


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--schema-dir", default=os.path.join(REPO_ROOT, "schema"))
    parser.add_argument("--out-dir", default=None, help="default: <schema-dir>/generated")
    parser.add_argument("--console-styles", default=DEFAULT_CONSOLE_STYLES,
                        help="the Console's copy of %s" % TS_NAME)
    parser.add_argument("--check", action="store_true", help="write nothing; fail if an output is stale")
    args = parser.parse_args(argv)
    out_dir = args.out_dir or os.path.join(args.schema_dir, "generated")
    try:
        outputs = generate(args.schema_dir)
    except (GenerationError, OSError, ValueError, KeyError, TypeError, ET.ParseError) as error:
        print("gen_gauge_styles: FAIL - %s" % error, file=sys.stderr)
        return 2
    paths = [(os.path.join(out_dir, name), text) for name, text in outputs.items()]
    paths.append((args.console_styles, outputs[TS_NAME]))
    stale = []
    for path, text in paths:
        name = os.path.basename(path)
        current = None
        if os.path.exists(path):
            with io.open(path, encoding="utf-8", newline="") as handle:
                current = handle.read()
        if current == text:
            continue
        if args.check:
            stale.append(name)
            diff = difflib.unified_diff((current or "").splitlines(), text.splitlines(), "committed/" + name, "generated/" + name, lineterm="", n=1)
            for line in list(diff)[:40]:
                print(line)
        else:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with io.open(path, "w", encoding="utf-8", newline="\n") as handle:
                handle.write(text)
            print("gen_gauge_styles: wrote %s" % os.path.relpath(path, REPO_ROOT))
    if stale:
        print("gen_gauge_styles: FAIL - stale: %s. Run 'python3 %s'." % (", ".join(stale), GENERATOR))
        return 1
    if args.check:
        print("gen_gauge_styles: OK - %s are current" % ", ".join(os.path.basename(path) for path, _ in paths))
    return 0


if __name__ == "__main__":
    sys.exit(main())
