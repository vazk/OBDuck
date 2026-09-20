#!/usr/bin/env python3
"""CI check: every variable-size protobuf field is bounded for nanopb.

    python3 tools/check_proto_options.py

`docs/14-wire-format.md`: nanopb `.options` gives every `bytes` and `string`
field a fixed `max_size`, so decoding performs no dynamic allocation. An
unbounded field compiles to a callback or a pointer and allocates at decode
time, in firmware, on a moving vehicle.

The check also fails when an options line names a field that does not exist.
nanopb ignores an unmatched pattern silently, so a typo removes a bound without
removing the line that claims to set it.

This does not need nanopb installed. It reads `protoc`'s descriptor set, so it
is the compiler's parse of the file, not a regular expression over the source.
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_SCHEMA_DIR = os.path.join(REPO_ROOT, "schema")

TYPE_STRING = 9
TYPE_BYTES = 12
LABEL_REPEATED = 3

SIZE_OPTIONS = ("max_size", "max_length")
COUNT_OPTIONS = ("max_count",)


# --- a very small protobuf wire reader, enough for FileDescriptorSet ---------


def read_varint(data, offset):
    result = 0
    shift = 0
    while True:
        byte = data[offset]
        offset += 1
        result |= (byte & 0x7F) << shift
        if not byte & 0x80:
            return result, offset
        shift += 7


def iterate_fields(data):
    offset = 0
    while offset < len(data):
        key, offset = read_varint(data, offset)
        number = key >> 3
        wire_type = key & 0x07
        if wire_type == 0:
            value, offset = read_varint(data, offset)
            yield number, value
        elif wire_type == 2:
            length, offset = read_varint(data, offset)
            yield number, data[offset : offset + length]
            offset += length
        elif wire_type == 5:
            yield number, data[offset : offset + 4]
            offset += 4
        elif wire_type == 1:
            yield number, data[offset : offset + 8]
            offset += 8
        else:
            raise ValueError("unsupported wire type {0}".format(wire_type))


class Field:
    def __init__(self, full_name, name, kind, label):
        self.full_name = full_name
        self.name = name
        self.kind = kind
        self.label = label

    @property
    def needs_size(self):
        return self.kind in (TYPE_STRING, TYPE_BYTES)

    @property
    def needs_count(self):
        return self.label == LABEL_REPEATED


def parse_message(data, prefix, fields):
    name = ""
    raw_fields = []
    nested = []
    for number, value in iterate_fields(data):
        if number == 1:
            name = value.decode("utf-8")
        elif number == 2:
            raw_fields.append(value)
        elif number == 3:
            nested.append(value)
    full_prefix = "{0}.{1}".format(prefix, name) if prefix else name
    for raw in raw_fields:
        field_name = ""
        kind = 0
        label = 0
        for number, value in iterate_fields(raw):
            if number == 1:
                field_name = value.decode("utf-8")
            elif number == 4:
                label = value
            elif number == 5:
                kind = value
        fields.append(
            Field("{0}.{1}".format(full_prefix, field_name), field_name, kind, label)
        )
    for raw in nested:
        parse_message(raw, full_prefix, fields)


def parse_descriptor_set(data):
    fields = []
    for number, value in iterate_fields(data):
        if number != 1:
            continue
        package = ""
        messages = []
        for inner_number, inner_value in iterate_fields(value):
            if inner_number == 2:
                package = inner_value.decode("utf-8")
            elif inner_number == 4:
                messages.append(inner_value)
        for message in messages:
            parse_message(message, package, fields)
    return fields


# --- the check --------------------------------------------------------------


def load_options(path):
    entries = {}
    problems = []
    with open(path, "r", encoding="utf-8") as handle:
        for number, line in enumerate(handle, start=1):
            stripped = line.split("#", 1)[0].strip()
            if not stripped:
                continue
            parts = stripped.split()
            pattern = parts[0]
            settings = {}
            for item in parts[1:]:
                if ":" not in item:
                    problems.append("{0}:{1}: '{2}' is not key:value".format(path, number, item))
                    continue
                key, value = item.split(":", 1)
                settings[key] = value
            if pattern in entries:
                problems.append("{0}:{1}: '{2}' is listed twice".format(path, number, pattern))
            if "*" in pattern:
                problems.append(
                    "{0}:{1}: wildcard pattern '{2}' is not allowed. Bound every field "
                    "explicitly so adding a field cannot silently inherit someone else's "
                    "budget.".format(path, number, pattern)
                )
            entries[pattern] = settings
    return entries, problems


def protoc_version(protoc):
    completed = subprocess.run([protoc, "--version"], capture_output=True, text=True, check=False)
    return completed.stdout.strip() or "unknown"


def describe(proto_path, schema_dir):
    protoc = shutil.which("protoc")
    if protoc is None:
        raise SystemExit("check_proto_options: protoc is not on PATH")
    with tempfile.TemporaryDirectory() as directory:
        output = os.path.join(directory, "descriptor.bin")
        completed = subprocess.run(
            [protoc, "--proto_path", schema_dir, "--descriptor_set_out", output, proto_path],
            capture_output=True,
            text=True,
            check=False,
        )
        if completed.returncode != 0:
            raise SystemExit(
                "check_proto_options: protoc rejected {0}:\n{1}".format(
                    proto_path, completed.stderr.strip()
                )
            )
        with open(output, "rb") as handle:
            return parse_descriptor_set(handle.read())


def check(proto_path, options_path, schema_dir, quiet=False):
    fields = describe(proto_path, schema_dir)
    entries, problems = load_options(options_path)
    known = {field.full_name for field in fields}

    bounded = 0
    for field in fields:
        settings = entries.get(field.full_name, {})
        if field.needs_size and not any(key in settings for key in SIZE_OPTIONS):
            problems.append(
                "{0} is a {1} field with no max_size. nanopb would allocate it at decode "
                "time.".format(field.full_name, "string" if field.kind == TYPE_STRING else "bytes")
            )
        elif field.needs_size:
            bounded += 1
        if field.needs_count and not any(key in settings for key in COUNT_OPTIONS):
            problems.append(
                "{0} is a repeated field with no max_count.".format(field.full_name)
            )
        elif field.needs_count:
            bounded += 1

    for pattern in entries:
        if pattern not in known:
            problems.append(
                "{0} names no field in {1}. nanopb ignores an unmatched pattern silently, "
                "so this line claims a bound it does not set.".format(
                    pattern, os.path.basename(proto_path)
                )
            )

    if problems:
        print("check_proto_options: FAIL", file=sys.stderr)
        for problem in problems:
            print("    {0}".format(problem), file=sys.stderr)
        return 1

    if not quiet:
        # The protoc version is printed, not assumed: versions.json pins 29.0 and
        # says both generators must see the same compiler generation.
        print(
            "check_proto_options: OK - {0}: {1} field(s), {2} bounded, accepted by {3}".format(
                os.path.basename(proto_path),
                len(fields),
                bounded,
                protoc_version(shutil.which("protoc")),
            )
        )
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--schema-dir", default=DEFAULT_SCHEMA_DIR)
    parser.add_argument("--proto", default=None, help="defaults to every .proto with options")
    parser.add_argument("--quiet", action="store_true")
    arguments = parser.parse_args(argv)

    if arguments.proto is not None:
        candidates = [arguments.proto]
    else:
        candidates = [
            os.path.join(arguments.schema_dir, name)
            for name in sorted(os.listdir(arguments.schema_dir))
            if name.endswith(".proto")
        ]
    if not candidates:
        print("check_proto_options: no .proto files found", file=sys.stderr)
        return 2

    status = 0
    for proto_path in candidates:
        options_path = proto_path[: -len(".proto")] + ".options"
        if not os.path.exists(options_path):
            print(
                "check_proto_options: {0} has no .options file. Every proto compiled by "
                "nanopb needs one.".format(os.path.basename(proto_path)),
                file=sys.stderr,
            )
            status = 1
            continue
        status |= check(proto_path, options_path, arguments.schema_dir, arguments.quiet)
    return status


if __name__ == "__main__":
    sys.exit(main())
