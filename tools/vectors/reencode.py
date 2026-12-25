#!/usr/bin/env python3
"""Recompute the bytes of the USB and command corpora from their protoc text.

    python3 tools/vectors/reencode.py            rewrite every stale hex and digest in place
    python3 tools/vectors/reencode.py --check    fail, naming each, if any is stale (CI)
    python3 tools/vectors/reencode.py FILE...    only these corpus files

The corpora's bytes come from `protoc --encode`, never from an endpoint, and every encoded
value sits beside the protoc text it was encoded from. This is what keeps the two together:
edit a `protoc_text`, run this, and the bytes follow. It knows these places:

    schema/testvectors/usb_messages_v1.json
        a case's `protoc_text` and `message` give its `encoded_hex`
    schema/testvectors/usb_exchanges_v1.json
        a request's or event's `protoc_text` and `message` give its `payload_hex`
        a played response's `protoc_text` and `message` give its `hex`
        a fixture bundle's `protoc_text` gives its `encoded_hex` (ProvisioningBundle),
        and its bytes give its `sha256_hex` and `length`
    schema/testvectors/command_authority_v1.json
        a step's `protoc_text` gives its `payload_hex` (obduck.ctl.CommandRequest)
        an expectation's `response_protoc_text` gives its `response_hex`
        (obduck.usb.ExecuteCommandResponse)

A request whose bytes were built by hand carries `payload_note` and no `protoc_text`, and is
left alone, as is every malformed case of usb_messages (`tolerated`, `rejected`), which protoc
cannot produce. Nothing else in a file changes: it is written back with the layout it has, two
spaces and a final newline.

Standard library only, plus `protoc` on PATH. The encodings run in parallel, one protoc per
value, because protoc encodes one message per call.
"""

import argparse
import concurrent.futures
import hashlib
import json
import os
import shutil
import subprocess
import sys

TOOLS_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO_ROOT = os.path.dirname(TOOLS_DIR)
SCHEMA_DIR = os.path.join(REPO_ROOT, "schema")
VECTORS_DIR = os.path.join(SCHEMA_DIR, "testvectors")

CORPORA = ("usb_messages_v1.json", "usb_exchanges_v1.json", "command_authority_v1.json")

PROTO_OF_PACKAGE = {
    "obduck.usb": "usb.proto",
    "obduck.ctl": "control.proto",
    "obduck.provisioning": "provisioning.proto",
}

BUNDLE = "obduck.provisioning.ProvisioningBundle"
COMMAND_REQUEST = "obduck.ctl.CommandRequest"
COMMAND_RESPONSE = "obduck.usb.ExecuteCommandResponse"


class Slot:
    """One encoded value and where it came from: `holder[key]` from `text` as `message`."""

    def __init__(self, path, holder, key, message, text, bundle=False):
        self.path = path
        self.holder = holder
        self.key = key
        self.message = message
        self.text = text
        self.bundle = bundle


def proto_for(message):
    package = message.rsplit(".", 1)[0]
    if package not in PROTO_OF_PACKAGE:
        raise ValueError("no schema file for " + message)
    return PROTO_OF_PACKAGE[package]


def encode(message, text, schema_dir=SCHEMA_DIR):
    completed = subprocess.run(
        ["protoc", "--proto_path=" + schema_dir, "--encode=" + message,
         os.path.join(schema_dir, proto_for(message))],
        input=text.encode("utf-8"), capture_output=True, check=False)
    if completed.returncode != 0:
        raise ValueError("protoc --encode={0}: {1}".format(
            message, completed.stderr.decode("utf-8", "replace").strip()))
    return completed.stdout.hex()


def slots_of(document):
    """Every encoded value the document derives from protoc text, in document order."""
    found = []

    def walk(node, path):
        if isinstance(node, list):
            for index, item in enumerate(node):
                walk(item, path + "[{0}]".format(index))
            return
        if not isinstance(node, dict):
            return
        text = node.get("protoc_text")
        if isinstance(text, str):
            message = node.get("message")
            if message is not None and "encoded_hex" in node:
                found.append(Slot(path, node, "encoded_hex", message, text))
            elif message is None and "encoded_hex" in node:
                found.append(Slot(path, node, "encoded_hex", BUNDLE, text, bundle=True))
            elif message is not None and "payload_hex" in node:
                found.append(Slot(path, node, "payload_hex", message, text))
            elif message is not None and "hex" in node:
                found.append(Slot(path, node, "hex", message, text))
            elif message is None and "payload_hex" in node:
                found.append(Slot(path, node, "payload_hex", COMMAND_REQUEST, text))
        response_text = node.get("response_protoc_text")
        if isinstance(response_text, str) and "response_hex" in node:
            found.append(Slot(path, node, "response_hex", COMMAND_RESPONSE, response_text))
        for key, value in node.items():
            walk(value, path + "." + key)

    walk(document, "$")
    return found


def reencode_document(document, schema_dir=SCHEMA_DIR, workers=8):
    """Recompute every slot in `document` in place. Returns the stale paths, in order."""
    slots = slots_of(document)
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        encoded = list(pool.map(lambda slot: encode(slot.message, slot.text, schema_dir), slots))
    stale = []
    for slot, value in zip(slots, encoded):
        if slot.holder.get(slot.key) != value:
            stale.append("{0}.{1}".format(slot.path, slot.key))
            slot.holder[slot.key] = value
        if slot.bundle:
            data = bytes.fromhex(value)
            derived = {"sha256_hex": hashlib.sha256(data).hexdigest(), "length": len(data)}
            for key, wanted in derived.items():
                if key in slot.holder and slot.holder[key] != wanted:
                    stale.append("{0}.{1}".format(slot.path, key))
                    slot.holder[key] = wanted
    return stale


def dump(document):
    return json.dumps(document, indent=2, ensure_ascii=False) + "\n"


def run(paths, check, schema_dir=SCHEMA_DIR, out=sys.stdout):
    """Reencode each file. Returns 0, or 1 when --check found anything stale."""
    total = 0
    for path in paths:
        with open(path, "r", encoding="utf-8") as handle:
            document = json.load(handle)
        stale = reencode_document(document, schema_dir)
        total += len(stale)
        name = os.path.relpath(path, REPO_ROOT)
        for entry in stale:
            out.write("{0}: {1} {2}\n".format(name, "stale" if check else "rewrote", entry))
        if stale and not check:
            with open(path, "w", encoding="utf-8") as handle:
                handle.write(dump(document))
    if check and total:
        out.write("{0} stale value(s); run python3 tools/vectors/reencode.py\n".format(total))
        return 1
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--check", action="store_true",
                        help="change nothing; fail if any hex or digest is stale")
    parser.add_argument("files", nargs="*", help="corpus files (default: all three)")
    arguments = parser.parse_args(argv)
    if shutil.which("protoc") is None:
        sys.stderr.write("reencode.py: protoc is not on PATH\n")
        return 2
    paths = arguments.files or [os.path.join(VECTORS_DIR, name) for name in CORPORA]
    return run(paths, arguments.check)


if __name__ == "__main__":
    sys.exit(main())
