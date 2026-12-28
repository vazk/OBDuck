#!/usr/bin/env python3
"""Check that display.proto's format 2 enums name exactly what the gauge sources define (D-100).

    python3 tools/check_gauge_enums.py
    python3 tools/check_gauge_enums.py --schema-dir DIR

Three enums in schema/display.proto list things that live elsewhere:

    GaugeStyle    every style in schema/gauge_styles/index.json
    ValueFont     every font_id of those styles' palettes
    DisplayUnit   every unit option in schema/gauge_catalogue/types.json

The proto is where the numbers live, because a value is permanent once a bundle carries it. This
check is what keeps the lists equal: a style, font or unit added to the sources without its
enum value fails here, and so does an enum value that names nothing. It also checks that every
example screen in schema/gauge_catalogue/screens/ names only styles, fonts and units the enums
have.

Exit status: 0 consistent, 1 a mismatch, 2 a file could not be read.
"""

import argparse
import glob
import json
import os
import re
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

ENUM_PATTERN = re.compile(r"\benum\s+(\w+)\s*\{(.*?)\}", re.DOTALL)
VALUE_PATTERN = re.compile(r"^\s*(\w+)\s*=\s*(\d+)\s*;", re.MULTILINE)


def read_json(path):
    with open(path, encoding="utf-8") as handle:
        return json.load(handle)


def proto_enums(proto_path):
    with open(proto_path, encoding="utf-8") as handle:
        text = re.sub(r"//[^\n]*", "", handle.read())
    enums = {}
    for name, body in ENUM_PATTERN.findall(text):
        enums[name] = [(value_name, int(number)) for value_name, number in VALUE_PATTERN.findall(body)]
    return enums


def ordered_unique(items):
    seen = []
    for item in items:
        if item not in seen:
            seen.append(item)
    return seen


def source_lists(schema_dir):
    index = read_json(os.path.join(schema_dir, "gauge_styles", "index.json"))
    styles = [entry["style_id"] for entry in index["styles"]]
    fonts = []
    for style_id in styles:
        style = read_json(os.path.join(schema_dir, "gauge_styles", style_id, "style.json"))
        fonts.extend(palette["font_id"] for palette in style["palettes"])
    types = read_json(os.path.join(schema_dir, "gauge_catalogue", "types.json"))
    units = []
    for quantity in types["units"].values():
        units.extend(quantity["options"].keys())
    return styles, ordered_unique(fonts), ordered_unique(units)


def compare(enum_name, prefix, values, expected_ids, problems):
    if values is None:
        problems.append("display.proto has no enum {0}".format(enum_name))
        return set()
    unspecified = prefix + "UNSPECIFIED"
    if (unspecified, 0) not in values:
        problems.append("{0}: {1} = 0 is missing".format(enum_name, unspecified))
    numbers = [number for _, number in values]
    if len(numbers) != len(set(numbers)):
        problems.append("{0}: a number is used twice".format(enum_name))
    declared = {name for name, number in values if number != 0}
    expected = {prefix + identifier.upper() for identifier in expected_ids}
    for name in sorted(expected - declared):
        problems.append("{0}: no value for {1}, which the sources define".format(enum_name, name))
    for name in sorted(declared - expected):
        problems.append("{0}: {1} names nothing in the sources".format(enum_name, name))
    return expected & declared


def check_screens(schema_dir, styles, fonts, units, problems):
    pattern = os.path.join(schema_dir, "gauge_catalogue", "screens", "**", "*.json")
    for path in sorted(glob.glob(pattern, recursive=True)):
        screen = read_json(path)
        where = os.path.relpath(path, schema_dir)
        for style in screen.get("styles", []):
            if style.get("style_id") not in styles:
                problems.append("{0}: style {1!r} has no GaugeStyle value".format(where, style.get("style_id")))
            if style.get("font_id") not in fonts:
                problems.append("{0}: font {1!r} has no ValueFont value".format(where, style.get("font_id")))
        for view in screen.get("views", []):
            for widget in view.get("widgets", []):
                for channel in widget.get("channels", []):
                    unit = channel.get("unit")
                    if unit is None and widget.get("kind") == "lamp":
                        continue
                    if unit not in units:
                        problems.append("{0}: unit {1!r} has no DisplayUnit value".format(where, unit))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--schema-dir", default=os.path.join(REPO_ROOT, "schema"))
    arguments = parser.parse_args(argv)

    try:
        enums = proto_enums(os.path.join(arguments.schema_dir, "display.proto"))
        styles, fonts, units = source_lists(arguments.schema_dir)
    except (OSError, ValueError, KeyError) as error:
        print("check_gauge_enums: cannot read the sources: {0}".format(error), file=sys.stderr)
        return 2

    problems = []
    compare("GaugeStyle", "GAUGE_STYLE_", enums.get("GaugeStyle"), styles, problems)
    compare("ValueFont", "VALUE_FONT_", enums.get("ValueFont"), fonts, problems)
    compare("DisplayUnit", "DISPLAY_UNIT_", enums.get("DisplayUnit"), units, problems)
    try:
        check_screens(arguments.schema_dir, set(styles), set(fonts), set(units), problems)
    except (OSError, ValueError) as error:
        print("check_gauge_enums: cannot read a screen: {0}".format(error), file=sys.stderr)
        return 2

    if problems:
        for problem in problems:
            print("check_gauge_enums: FAIL - {0}".format(problem))
        return 1
    print("check_gauge_enums: OK - {0} styles, {1} value fonts, {2} display units".format(
        len(styles), len(fonts), len(units)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
