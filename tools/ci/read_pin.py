#!/usr/bin/env python3
"""Read a pinned toolchain version out of versions.json.

versions.json is the single place a version is written down. Scripts, the Makefile and the
GitHub workflow all come through here, so a pin can be changed in one file and nothing is
left behind holding the old number.

    tools/ci/read_pin.py esp_idf.version    ->  v5.5.5
    tools/ci/read_pin.py --list             ->  every pinned leaf, one per line
"""

import json
import pathlib
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
PINS_PATH = REPO_ROOT / "versions.json"


def load_pins():
    if not PINS_PATH.is_file():
        sys.stderr.write("read_pin.py: {} is missing\n".format(PINS_PATH))
        raise SystemExit(2)

    with PINS_PATH.open("r", encoding="utf-8") as handle:
        return json.load(handle)


# Prose fields. Readable in the file itself; noise in a version listing.
ANNOTATION_KEYS = ("note", "verified")


def iterate_leaves(node, prefix=""):
    if isinstance(node, dict):
        for key, value in node.items():
            if key.startswith("_") or key in ANNOTATION_KEYS:
                continue
            child_prefix = "{}.{}".format(prefix, key) if prefix else key
            for item in iterate_leaves(value, child_prefix):
                yield item
    elif isinstance(node, list):
        return
    else:
        yield (prefix, node)


def lookup(pins, dotted_key):
    node = pins
    for segment in dotted_key.split("."):
        if not isinstance(node, dict) or segment not in node:
            sys.stderr.write(
                "read_pin.py: no pinned value at '{}' in versions.json\n".format(dotted_key)
            )
            raise SystemExit(2)
        node = node[segment]

    if isinstance(node, (dict, list)):
        sys.stderr.write(
            "read_pin.py: '{}' is a group, not a value. Try --list.\n".format(dotted_key)
        )
        raise SystemExit(2)

    return node


def format_value(value):
    # Shell callers compare these as text, so a bool prints as true/false, not True/False.
    if isinstance(value, bool):
        return "true" if value else "false"
    return str(value)


def main(argv):
    if len(argv) != 2:
        sys.stderr.write(__doc__)
        return 2

    pins = load_pins()

    if argv[1] in ("--list", "-l"):
        for key, value in iterate_leaves(pins):
            print("{} = {}".format(key, format_value(value)))
        return 0

    print(format_value(lookup(pins, argv[1])))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
