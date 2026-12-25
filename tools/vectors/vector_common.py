"""What the vector generators under tools/vectors/ share: protoc, bytes text, floats, output.

The generators write hand-authored vector files, the kind `schema/README.md` says must not
change when `signals.yaml` changes. They exist because the last corpora lost theirs, and a corpus
nobody can regenerate is a corpus nobody dares correct. Each one has a `--check` mode that
`make schema-test` runs, so a hand edit to a committed file fails the build.

Every `hex` a generator writes comes from `protoc --encode` on the `protoc_text` beside it,
except where the case's `payload_note` says how the bytes were built from protoc output. The
expectations are written by hand in the generator, from the decision text, and never computed
by a codec: the Python self-checks in tools/tests/ replay them through a model of their own.
"""

import json
import os
import struct
import subprocess
import sys

TOOLS_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO_ROOT = os.path.dirname(TOOLS_DIR)
SCHEMA_DIR = os.path.join(REPO_ROOT, "schema")
VECTORS_DIR = os.path.join(SCHEMA_DIR, "testvectors")

EXIT_OK = 0
EXIT_STALE = 1
EXIT_FAILED = 2


class GeneratorError(Exception):
    pass


def protoc_encode(message, proto, text):
    """The bytes `protoc --encode=<message> <proto>` makes of a text-format message."""
    try:
        completed = subprocess.run(
            ["protoc", "--proto_path=" + SCHEMA_DIR, "--encode=" + message,
             os.path.join(SCHEMA_DIR, proto)],
            input=text.encode("utf-8"), capture_output=True, check=False)
    except FileNotFoundError:
        raise GeneratorError("protoc is not on PATH")
    if completed.returncode != 0:
        raise GeneratorError("protoc --encode={0} failed on:\n{1}\n{2}".format(
            message, text, completed.stderr.decode("utf-8", "replace")))
    return completed.stdout


def text_bytes(data):
    """A text-format string literal holding exactly these bytes."""
    return '"' + "".join("\\x{0:02x}".format(byte) for byte in data) + '"'


def text_string(value):
    """A text-format string literal for a str, escaping everything outside printable ASCII."""
    out = []
    for byte in value.encode("utf-8"):
        if byte in (0x22, 0x5C) or byte < 0x20 or byte > 0x7E:
            out.append("\\x{0:02x}".format(byte))
        else:
            out.append(chr(byte))
    return '"' + "".join(out) + '"'


def f32(value):
    """The binary32 value nearest `value`, as the double that represents it exactly."""
    return struct.unpack("<f", struct.pack("<f", value))[0]


def f32_bits(value):
    return "{0:08x}".format(struct.unpack("<I", struct.pack("<f", value))[0])


def text_float(value):
    """A text-format float that protoc reads back as exactly this binary32 value."""
    if value != value:
        return "nan"
    if value in (float("inf"), float("-inf")):
        return "inf" if value > 0 else "-inf"
    if value == 0.0 and str(value).startswith("-"):
        return "-0"
    exact = f32(value)
    if exact == int(exact) and abs(exact) < 1e15:
        return str(int(exact))
    return repr(exact)


def varint(value):
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def length_delimited(field_number, payload):
    """A length-delimited field (wire type 2), for the few cases protoc text cannot express."""
    return varint((field_number << 3) | 2) + varint(len(payload)) + payload


def dumps(document):
    return json.dumps(document, indent=2, ensure_ascii=True) + "\n"


def write_or_check(path, document, check):
    """Write the file, or with `check` report whether the committed one is current."""
    text = dumps(document)
    relative = os.path.relpath(path, REPO_ROOT)
    if check:
        try:
            with open(path, "r", encoding="utf-8") as handle:
                current = handle.read()
        except FileNotFoundError:
            current = None
        if current != text:
            sys.stderr.write("{0} is stale: run python3 {1}\n".format(
                relative, os.path.relpath(sys.argv[0], REPO_ROOT)))
            return EXIT_STALE
        print("up to date   {0}".format(relative))
        return EXIT_OK
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text)
    print("wrote        {0}".format(relative))
    return EXIT_OK
