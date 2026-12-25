#!/usr/bin/env python3
"""Generate the committed Console protobuf sources from `schema/*.proto` (R5).

    schema/control.proto      -> app_console/src/protocol/generated/control.ts
    schema/display.proto      -> app_console/src/protocol/generated/display.ts
    schema/usb.proto          -> app_console/src/protocol/generated/usb.ts
    schema/provisioning.proto -> app_console/src/protocol/generated/provisioning.ts

Usage:

    python3 tools/gen_ts_proto.py              write the generated sources
    python3 tools/gen_ts_proto.py --check      fail if anything on disk is stale (CI)
    python3 tools/gen_ts_proto.py --where      print the tools this run would use

This is the Console's half of the pair whose firmware half is
`tools/gen_nanopb.py`. Both endpoints encode the same two `.proto` files with a
generated codec, and both generated outputs are committed so that a build needs
neither a generator nor a network. The property that matters is not that the two
generators agree with each other - it is that each agrees with
`schema/testvectors/usb_messages_v1.json`, whose bytes come from `protoc`.

Why the outputs are committed rather than generated at build time: `npm run
build` must work on a machine with no protoc, exactly as the firmware build works
with no nanopb generator. Staleness is a CI check, not a build step.

**The generated decoder is not the whole codec.** ts-proto's `decode` skips a
known field that arrives with the wrong wire type, because that is what the
protobuf specification permits. This protocol refuses it - see D-053 and the
`wrong_wire_type_for_known_field` case in the rejected corpus - and nothing
generated enforces a `max_size` or `max_count` either,
so this script also emits `descriptors.ts`, the per-field wire types and bounds
that `messages.ts` enforces before and after decoding. Deleting that table does
not cause a type error; it silently loosens the protocol.

Exit status: 0 generated or up to date, 1 stale, 2 a real failure, 3 the
generator or protoc is unavailable so nothing was checked. CI maps 3 to a loud
skip rather than a green tick, the same as the nanopb generator.
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_SCHEMA_DIR = os.path.join(REPO_ROOT, "schema")
DEFAULT_OUT_DIR = os.path.join(
    REPO_ROOT, "app_console", "src", "protocol", "generated"
)
CONSOLE_DIR = os.path.join(REPO_ROOT, "app_console")
VERSIONS_PATH = os.path.join(REPO_ROOT, "versions.json")

PROTO_FILES = ("control.proto", "display.proto", "usb.proto", "provisioning.proto")

# snakeToCamel=false keeps `human_detail` spelled as the wire spells it, which is
# also what app_console's lint rule requires of every other identifier.
# forceLong=number keeps `uint64` as a JavaScript number: the two uint64 fields in
# this schema are a microsecond clock and a byte count, both far below 2^53, and a
# bigint would change every call site for no gain. useOptionals=none keeps proto3
# scalars always present, so a decoded message never has a missing field.
TS_PROTO_OPTIONS = (
    "snakeToCamel=false",
    "forceLong=number",
    "useOptionals=none",
    "outputJsonMethods=false",
    "outputPartialMethods=false",
    "outputTypeRegistry=false",
    "outputClientImpl=false",
    "unrecognizedEnum=false",
    "esModuleInterop=true",
    "initializeFieldsAsUndefined=false",
)

EXIT_OK = 0
EXIT_STALE = 1
EXIT_FAILED = 2
EXIT_UNAVAILABLE = 3

GENERATED_HEADER = """// GENERATED FILE - DO NOT EDIT.
//
// Written by tools/gen_ts_proto.py from schema/{sources}.
// Regenerate with `python3 tools/gen_ts_proto.py`; `--check` fails when this file
// is stale. Everything here is derived from the .proto and its .options; change
// those, not this.
"""


class Unavailable(Exception):
    """A tool this script needs is not installed. Not a failure, a skip."""


class GeneratorError(Exception):
    """Something this script must not paper over."""


def pinned_version():
    """Return the ts-proto version `versions.json` pins."""
    with open(VERSIONS_PATH, "r", encoding="utf-8") as handle:
        pins = json.load(handle)
    try:
        return pins["ts_proto"]["version"]
    except (KeyError, TypeError):
        raise GeneratorError("versions.json has no ts_proto.version pin")


def installed_version():
    """Return the ts-proto version actually installed under app_console."""
    path = os.path.join(CONSOLE_DIR, "node_modules", "ts-proto", "package.json")
    if not os.path.exists(path):
        raise Unavailable(
            "ts-proto is not installed. Run 'npm install' in app_console; the version "
            "comes from its package.json, which versions.json pins."
        )
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle).get("version")


def find_protoc():
    protoc = shutil.which("protoc")
    if protoc is None:
        raise Unavailable("protoc is not on PATH")
    return protoc


def find_plugin():
    plugin = os.path.join(CONSOLE_DIR, "node_modules", ".bin", "protoc-gen-ts_proto")
    if not os.path.exists(plugin):
        raise Unavailable(
            "protoc-gen-ts_proto is not installed. Run 'npm install' in app_console."
        )
    return plugin


def check_versions_agree():
    """Refuse a generator whose version differs from the pin.

    The same rule as the nanopb generator, for the same reason: a generator that is
    not the pinned one produces output nobody reviewed, and the diff looks like
    ordinary churn.
    """
    pinned = pinned_version()
    installed = installed_version()
    if installed != pinned:
        raise GeneratorError(
            "app_console has ts-proto {0} but versions.json pins {1}. Install the pinned "
            "version; generated output from another one is not reviewable as a "
            "diff.".format(installed, pinned)
        )
    return pinned


def generate_into(directory, schema_dir, protoc, plugin):
    """Run protoc into `directory`. Returns `{filename: text}`."""
    command = [
        protoc,
        "--plugin=protoc-gen-ts_proto={0}".format(plugin),
        "--ts_proto_out={0}".format(directory),
        "--ts_proto_opt={0}".format(",".join(TS_PROTO_OPTIONS)),
        "--proto_path=.",
    ]
    command.extend(PROTO_FILES)

    # cwd is schema/ so that `import "control.proto"` resolves, exactly as in
    # tools/gen_nanopb.py.
    completed = subprocess.run(
        command, cwd=schema_dir, capture_output=True, text=True, check=False
    )
    if completed.returncode != 0:
        raise GeneratorError(
            "protoc failed:\n{0}".format((completed.stderr or completed.stdout).strip())
        )

    produced = {}
    for proto in PROTO_FILES:
        name = proto[: -len(".proto")] + ".ts"
        path = os.path.join(directory, name)
        if not os.path.exists(path):
            raise GeneratorError("the generator produced no {0}".format(name))
        with open(path, "r", encoding="utf-8") as handle:
            produced[name] = handle.read()
    return produced


def assert_no_long_library(produced):
    """Fail if the output depends on a Long shim.

    `forceLong=number` is supposed to prevent it. If a future field type reaches for
    `long`, the Console gains an undeclared runtime dependency that only fails when
    that message is first decoded - at which point it is a field report, not a build
    error.
    """
    offenders = [name for name, text in sorted(produced.items()) if '"long"' in text]
    if offenders:
        raise GeneratorError(
            "generated code imports the 'long' package: {0}. forceLong=number should "
            "prevent this; a new field type has defeated it.".format(", ".join(offenders))
        )


# --- the two tables the generated code does not give us ---------------------
#
# Everything below reads `protoc`'s own descriptor set, through the primitives in
# check_proto_options.py, so the tables are the compiler's parse of the schema
# rather than a regular expression over it.

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from check_proto_options import (  # noqa: E402  (after the module docstring on purpose)
    LABEL_REPEATED,
    TYPE_BYTES,
    TYPE_STRING,
    iterate_fields,
    load_options,
)

TYPE_MESSAGE = 11

# Varint scalars, by how wide their domain is. A 32-bit field may not carry a value
# that does not fit in 32 bits - the uint32_field_beyond_32_bits case in the rejected
# corpus - while a 64-bit one is bounded only by the ten-byte varint rule.
VARINT_BITS_BY_KIND = {
    3: 64,   # int64
    4: 64,   # uint64
    5: 32,   # int32
    8: 32,   # bool
    13: 32,  # uint32
    14: 32,  # enum
    17: 32,  # sint32
    18: 64,  # sint64
}

# FieldDescriptorProto.type -> the wire type that field is encoded with.
WIRE_TYPE_BY_KIND = {
    1: 1,   # double    -> FIXED64
    2: 5,   # float     -> FIXED32
    3: 0,   # int64     -> VARINT
    4: 0,   # uint64    -> VARINT
    5: 0,   # int32     -> VARINT
    6: 1,   # fixed64   -> FIXED64
    7: 5,   # fixed32   -> FIXED32
    8: 0,   # bool      -> VARINT
    9: 2,   # string    -> LENGTH
    11: 2,  # message   -> LENGTH
    12: 2,  # bytes     -> LENGTH
    13: 0,  # uint32    -> VARINT
    14: 0,  # enum      -> VARINT
    15: 5,  # sfixed32  -> FIXED32
    16: 1,  # sfixed64  -> FIXED64
    17: 0,  # sint32    -> VARINT
    18: 0,  # sint64    -> VARINT
}

# A repeated field of a scalar type may arrive packed, as one length-delimited
# run, or unpacked as one record per element. Both are legal for the same field
# number, so both are listed. A repeated message field is never packable.
PACKABLE_KINDS = frozenset(WIRE_TYPE_BY_KIND) - {9, 11, 12}


class DescribedField:
    def __init__(self, full_name, name, number, kind, label, type_name):
        self.full_name = full_name
        self.name = name
        self.number = number
        self.kind = kind
        self.label = label
        self.type_name = type_name.lstrip(".")

    @property
    def wire_types(self):
        base = WIRE_TYPE_BY_KIND.get(self.kind)
        if base is None:
            raise GeneratorError(
                "{0} has protobuf type {1}, which this generator does not know how to "
                "encode. Add it to WIRE_TYPE_BY_KIND.".format(self.full_name, self.kind)
            )
        if self.label == LABEL_REPEATED and self.kind in PACKABLE_KINDS:
            return sorted({base, 2})
        return [base]

    @property
    def varint_bits(self):
        # A repeated varint scalar is bounded element by element, packed or not, so it
        # carries its width as a singular one does.
        return VARINT_BITS_BY_KIND.get(self.kind)

    @property
    def shape(self):
        if self.label == LABEL_REPEATED:
            return "repeated"
        if self.kind == TYPE_STRING:
            return "string"
        if self.kind == TYPE_BYTES:
            return "bytes"
        if self.kind == TYPE_MESSAGE:
            return "message"
        return "scalar"


def walk_message(data, prefix, out):
    """Collect every field of a message and its nested messages, with numbers."""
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
    full_name = "{0}.{1}".format(prefix, name) if prefix else name

    described = []
    for raw in raw_fields:
        field_name = ""
        field_number = 0
        kind = 0
        label = 0
        type_name = ""
        for number, value in iterate_fields(raw):
            if number == 1:
                field_name = value.decode("utf-8")
            elif number == 3:
                field_number = value
            elif number == 4:
                label = value
            elif number == 5:
                kind = value
            elif number == 6:
                type_name = value.decode("utf-8")
        described.append(
            DescribedField(
                "{0}.{1}".format(full_name, field_name),
                field_name,
                field_number,
                kind,
                label,
                type_name,
            )
        )
    # A message with no fields still belongs in the registry: a message missing from
    # it is one the walker cannot check, and silently not checking is the failure
    # mode this whole file exists to prevent.
    out[full_name] = described
    for raw in nested:
        walk_message(raw, full_name, out)


def describe_messages(schema_dir, protoc):
    """Return `{message full name: [DescribedField]}` for every message in the schema."""
    messages = {}
    with tempfile.TemporaryDirectory() as directory:
        output = os.path.join(directory, "descriptor.bin")
        command = [protoc, "--proto_path", schema_dir, "--descriptor_set_out", output]
        command.extend(os.path.join(schema_dir, name) for name in PROTO_FILES)
        completed = subprocess.run(command, capture_output=True, text=True, check=False)
        if completed.returncode != 0:
            raise GeneratorError(
                "protoc rejected the schema:\n{0}".format(completed.stderr.strip())
            )
        with open(output, "rb") as handle:
            data = handle.read()

    for number, value in iterate_fields(data):
        if number != 1:
            continue
        package = ""
        raw_messages = []
        for inner_number, inner_value in iterate_fields(value):
            if inner_number == 2:
                package = inner_value.decode("utf-8")
            elif inner_number == 4:
                raw_messages.append(inner_value)
        for raw in raw_messages:
            walk_message(raw, package, messages)
    return messages


def load_bounds(schema_dir, messages):
    """Return `{field full name: (value, unit)}` from the `.options` files.

    A string's `max_size` is its character budget plus one, because nanopb's char
    array carries a terminator (see the header of schema/usb.options). The Console
    has no terminator, so the number recorded here is `max_size - 1`. Getting this
    backwards makes every string field one character too generous, which no test
    would catch except the one vector sitting exactly on the boundary.
    """
    entries = {}
    problems = []
    for proto in PROTO_FILES:
        options_path = os.path.join(schema_dir, proto[: -len(".proto")] + ".options")
        found, trouble = load_options(options_path)
        problems.extend(trouble)
        entries.update(found)
    if problems:
        raise GeneratorError("\n".join(problems))

    by_name = {}
    for fields in messages.values():
        for field in fields:
            by_name[field.full_name] = field

    bounds = {}
    for pattern, settings in entries.items():
        field = by_name.get(pattern)
        if field is None:
            raise GeneratorError(
                "{0} is bounded in a .options file but is not a field in the schema. "
                "tools/check_proto_options.py should have caught this.".format(pattern)
            )
        if "max_count" in settings:
            bounds[pattern] = (int(settings["max_count"]), "elements")
        elif "max_size" in settings:
            size = int(settings["max_size"])
            if field.kind == TYPE_STRING:
                bounds[pattern] = (size - 1, "characters")
            elif field.kind == TYPE_BYTES:
                bounds[pattern] = (size, "bytes")
            else:
                raise GeneratorError(
                    "{0} has max_size but is neither a string nor bytes".format(pattern)
                )
    return bounds


def ts_identifier(full_name):
    """`obduck.usb.HelloResponse` -> `OBDUCK_USB_HELLO_RESPONSE`."""
    tail = full_name.replace(".", "_")
    return re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", tail).upper()


def render_descriptors(schema_dir, messages):
    """Emit the per-field facts the generated codec does not enforce."""
    bounds = load_bounds(schema_dir, messages)

    lines = [
        GENERATED_HEADER.format(sources="control.proto, usb.proto and their .options"),
        "//",
        "// What the generated encode/decode does NOT do, in one table.",
        "//",
        "// 1. A known field arriving with the wrong wire type is skipped by the generated",
        "//    decode(), because the protobuf specification permits that. This protocol",
        "//    refuses it - D-053, and the wrong_wire_type_for_known_field case in the",
        "//    rejected corpus. `wire_types` is what a decoder checks before decoding.",
        "// 2. Nothing generated enforces a length. nanopb enforces every max_size and",
        "//    max_count on the firmware, so the Console enforces the same numbers here.",
        "//    A string bound is the character budget: one less than the .options",
        "//    max_size, which sizes a C array that also holds a terminator.",
        "// 3. A well-formed varint may still be out of its field's domain. `bits` says how",
        "//    wide that domain is, so a 2^32 on a uint32 field is refused rather than",
        "//    silently truncated - the uint32_field_beyond_32_bits case in the corpus.",
        "//",
        "// A field number absent from a message's entry is unknown, and an unknown field is",
        "// skipped rather than refused - that is what lets a newer minor add one (D-053).",
        "",
        "/** One field of one message: everything about it the wire code has to know. */",
        "export interface FieldSpec {",
        "    /** The field's name in the .proto, for error messages. */",
        "    readonly name: string;",
        "    /** Every wire type this field may legally arrive with. */",
        "    readonly wire_types: readonly number[];",
        "    /** How the field is shaped, which decides what its bound counts. */",
        '    readonly shape: "scalar" | "string" | "bytes" | "message" | "repeated";',
        "    /** 32 or 64: how wide a varint field's domain is, each element's for a repeated",
        "     * one. Absent when not a varint. */",
        "    readonly bits?: 32 | 64;",
        "    /** The submessage's full name, so a walker can recurse into it. */",
        "    readonly message?: string;",
        "    /** Characters, bytes or elements. Absent when the field is not bounded. */",
        "    readonly bound?: number;",
        "}",
        "",
        "/** Field number to its specification. */",
        "export type MessageSpec = Readonly<Record<number, FieldSpec>>;",
        "",
    ]

    for full_name in sorted(messages):
        fields = messages[full_name]
        lines.append(
            'const {0}: MessageSpec = {{'.format(ts_identifier(full_name))
        )
        for field in sorted(fields, key=lambda item: item.number):
            parts = [
                'name: "{0}"'.format(field.name),
                "wire_types: [{0}]".format(
                    ", ".join(str(value) for value in field.wire_types)
                ),
                'shape: "{0}"'.format(field.shape),
            ]
            bits = field.varint_bits
            if bits is not None:
                parts.append("bits: {0}".format(bits))
            if field.kind == TYPE_MESSAGE:
                parts.append('message: "{0}"'.format(field.type_name))
            bound = bounds.get(field.full_name)
            if bound is not None:
                parts.append("bound: {0}".format(bound[0]))
            lines.append("    {0}: {{ {1} }},".format(field.number, ", ".join(parts)))
        lines.append("};")
        lines.append("")

    lines.append("/** Every message in the schema, by its fully qualified name. */")
    lines.append("export const MESSAGES: Readonly<Record<string, MessageSpec>> = {")
    for full_name in sorted(messages):
        lines.append('    "{0}": {1},'.format(full_name, ts_identifier(full_name)))
    lines.append("};")
    lines.append("")
    lines.append(
        "/** Look a message up, or throw: an absent one would otherwise go unchecked. */"
    )
    lines.append("export const spec_of = (message: string): MessageSpec => {")
    lines.append("    const found = MESSAGES[message];")
    lines.append("    if (found === undefined) {")
    lines.append("        throw new Error(`no descriptor is generated for ${message}`);")
    lines.append("    }")
    lines.append("    return found;")
    lines.append("};")
    lines.append("")
    return "\n".join(lines)


# --- driver ------------------------------------------------------------------


def read(path):
    if not os.path.exists(path):
        return None
    with open(path, "r", encoding="utf-8") as handle:
        return handle.read()


def build_all(schema_dir, protoc, plugin):
    """Return `{filename: text}` for every file this generator owns."""
    with tempfile.TemporaryDirectory() as directory:
        produced = generate_into(directory, schema_dir, protoc, plugin)
    assert_no_long_library(produced)

    # The header goes on the generated .ts too. ts-proto writes its own "Code
    # generated by protoc-gen-ts_proto" line, but not the regeneration command,
    # and the first thing a reader needs is how to change the file legitimately.
    for name in list(produced):
        produced[name] = (
            GENERATED_HEADER.format(sources=name[: -len(".ts")] + ".proto")
            + "\n"
            + produced[name]
        )

    messages = describe_messages(schema_dir, protoc)
    produced["descriptors.ts"] = render_descriptors(schema_dir, messages)
    return produced


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--schema-dir", default=DEFAULT_SCHEMA_DIR)
    parser.add_argument("--out-dir", default=DEFAULT_OUT_DIR)
    parser.add_argument(
        "--check",
        action="store_true",
        help="write nothing; fail if any generated source on disk is stale (CI)",
    )
    parser.add_argument(
        "--where",
        action="store_true",
        help="print the protoc and generator this run would use, then stop",
    )
    parser.add_argument("--quiet", action="store_true")
    arguments = parser.parse_args(argv)

    try:
        protoc = find_protoc()
        plugin = find_plugin()
    except Unavailable as error:
        print("gen_ts_proto: {0}".format(error), file=sys.stderr)
        return EXIT_UNAVAILABLE

    try:
        version = check_versions_agree()
        if arguments.where:
            print("protoc       {0}".format(protoc))
            print("generator    {0}".format(plugin))
            print("version      ts-proto {0}".format(version))
            return EXIT_OK
        produced = build_all(arguments.schema_dir, protoc, plugin)
    except Unavailable as error:
        print("gen_ts_proto: {0}".format(error), file=sys.stderr)
        return EXIT_UNAVAILABLE
    except GeneratorError as error:
        print("gen_ts_proto: {0}".format(error), file=sys.stderr)
        return EXIT_FAILED

    relative = os.path.relpath(arguments.out_dir, REPO_ROOT)

    if arguments.check:
        stale = [
            name
            for name, text in sorted(produced.items())
            if read(os.path.join(arguments.out_dir, name)) != text
        ]
        if stale:
            print(
                "gen_ts_proto: stale generated sources (run tools/gen_ts_proto.py):",
                file=sys.stderr,
            )
            for name in stale:
                print("    {0}/{1}".format(relative, name), file=sys.stderr)
            return EXIT_STALE
        if not arguments.quiet:
            print(
                "gen_ts_proto: up to date; ts-proto {0}, {1} file(s)".format(
                    version, len(produced)
                )
            )
        return EXIT_OK

    os.makedirs(arguments.out_dir, exist_ok=True)
    for name, text in sorted(produced.items()):
        with open(os.path.join(arguments.out_dir, name), "w", encoding="utf-8") as handle:
            handle.write(text)
        if not arguments.quiet:
            print("wrote        {0}/{1}".format(relative, name))
    if not arguments.quiet:
        print("generator    ts-proto {0}".format(version))
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
