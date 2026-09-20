#!/usr/bin/env python3
"""Run the schema test vectors against this repository's implementation.

    python3 tools/run_vectors.py

`docs/14-wire-format.md`: "Every production endpoint that implements a format
must pass that format's vectors." This is the host/Python endpoint runner for the
two step-2 formats. The firmware C/C++ runner in `lib_firmware` and the Console
TypeScript runner in `app_console` consume the same JSON files; a vector
committed without every applicable endpoint runner is not a closed gate.

Every vector file carries a `negative` array, and this runner fails if a negative
case does **not** fail. A runner that cannot fail proves nothing, which is why
`MVP-PLAN.md` step 2 makes a deliberately invalid vector an exit criterion.
Point `--vectors` at `tools/testdata/invalid_vectors/` to watch it fail on
purpose.
"""

import argparse
import hashlib
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from obduck_schema import canonical, dbc, model, obd, replay

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_SIGNALS = os.path.join(REPO_ROOT, "schema", "signals.yaml")
DEFAULT_VECTORS = os.path.join(REPO_ROOT, "schema", "testvectors")
DEFAULT_PROFILE_ROOT = os.path.join(REPO_ROOT, "schema", "vehicle")

IDENTITY_FILE = "sigdict_identity_v1.json"
TOMBSTONE_FILE = "sigdict_tombstone_v1.json"
DECODE_FILE = "signal_decode_v1.json"


class Results:
    def __init__(self):
        self.passed = 0
        self.failures = []

    def check(self, name, condition, detail=""):
        if condition:
            self.passed += 1
        else:
            self.failures.append("{0}: {1}".format(name, detail))

    def fail(self, name, detail):
        self.failures.append("{0}: {1}".format(name, detail))


def run_identity_vector(path, results, label="identity"):
    with open(path, "r", encoding="utf-8") as handle:
        document = json.load(handle)

    expected = document["expected"]
    text = expected["canonical_text"]
    data = text.encode("utf-8")

    results.check(
        label + "/canonical_form",
        document.get("canonical_form") == canonical.CANONICAL_TAG,
        "vector declares {0}, this implementation writes {1}".format(
            document.get("canonical_form"), canonical.CANONICAL_TAG
        ),
    )
    results.check(
        label + "/length",
        len(data) == expected["canonical_length_bytes"],
        "{0} bytes, vector says {1}".format(len(data), expected["canonical_length_bytes"]),
    )

    try:
        entries = canonical.parse(text)
    except ValueError as error:
        results.fail(label + "/parse", str(error))
        entries = []

    digest = hashlib.sha256(data).hexdigest()
    results.check(
        label + "/sha256",
        digest == expected["canonical_sha256_hex"],
        "computed {0}, vector says {1}".format(digest, expected["canonical_sha256_hex"]),
    )

    lookup = dict(entries)
    for slot in expected["slots"]:
        prefix = "slot.{0:03d}".format(slot["slot"])
        for field in ("name", "unit", "type", "status"):
            key = "{0}.{1}".format(prefix, field)
            results.check(
                "{0}/{1}".format(label, key),
                lookup.get(key) == str(slot[field]),
                "canonical text has {0!r}, vector table says {1!r}".format(
                    lookup.get(key), slot[field]
                ),
            )

    for case in document.get("negative", []):
        name = "{0}/negative/{1}".format(label, case["name"])
        candidate = case["canonical_text"]
        if case["expect"] == "reject":
            try:
                canonical.parse(candidate)
            except ValueError:
                results.passed += 1
            else:
                results.fail(name, "accepted a serialization it must reject")
        elif case["expect"] == "hash_differs":
            candidate_digest = hashlib.sha256(candidate.encode("utf-8")).hexdigest()
            results.check(
                name,
                candidate_digest != expected["canonical_sha256_hex"],
                "a mutated dictionary produced the same identity",
            )
        else:
            results.fail(name, "unknown expectation {0!r}".format(case["expect"]))


def run_decode_vector(path, dictionary, profile, results):
    with open(path, "r", encoding="utf-8") as handle:
        document = json.load(handle)

    tolerance = document.get("tolerance", 1e-6)
    by_slot = {signal.slot: signal for signal in dictionary.active_signals}

    results.check(
        "decode/dictionary_binding",
        document["dictionary_sha256_hex"] == canonical.identity(dictionary)[1],
        "the vector was generated against a different dictionary",
    )

    for case in document["cases"]:
        name = "decode/{0}".format(case["name"])
        frame = case["frame"]
        data = bytes.fromhex(frame["data_hex"])
        frame_id = int(frame["id_hex"], 16)
        expect = case["expect"]
        signal = by_slot.get(expect["slot"])
        if signal is None:
            results.fail(name, "slot {0} is not in the dictionary".format(expect["slot"]))
            continue
        try:
            value = _decode_one(profile, signal, frame_id, data)
        except Exception as error:  # noqa: BLE001 - a decode failure is a vector failure
            results.fail(name, "decode raised {0}".format(error))
            continue
        if value is None:
            results.fail(name, "decoded nothing")
            continue
        results.check(
            name,
            abs(value - expect["value"]) <= tolerance * max(1.0, abs(expect["value"])),
            "decoded {0}, vector expects {1}".format(value, expect["value"]),
        )

    for case in document.get("negative", []):
        name = "decode/negative/{0}".format(case["name"])
        frame = case["frame"]
        data = bytes.fromhex(frame["data_hex"])
        frame_id = int(frame["id_hex"], 16)
        outcome = _decode_any(profile, frame_id, data)
        if case["expect"] == "reject":
            results.check(
                name, outcome == "rejected", "expected a rejection, got {0}".format(outcome)
            )
        elif case["expect"] == "ignore":
            results.check(
                name, outcome == "ignored", "expected no value, got {0}".format(outcome)
            )
        else:
            results.fail(name, "unknown expectation {0!r}".format(case["expect"]))


def _decode_one(profile, signal, frame_id, data):
    source = signal.source
    if source.kind == "dbc_signal":
        message = profile.dbc.message_for_id(frame_id)
        if message is None or message.name != source.message:
            raise ValueError("frame 0x{0:X} is not {1}".format(frame_id, source.message))
        return message.decode(data)[source.signal]
    if frame_id != profile.diagnostics.response_id:
        raise ValueError("frame 0x{0:X} is not the diagnostic response id".format(frame_id))
    result = obd.decode_response(profile.diagnostics, data)
    if result is None:
        return None
    mode, pid, value = result
    if (mode, pid) != (source.mode, source.pid):
        raise ValueError("response carries PID 0x{0:02X}, expected 0x{1:02X}".format(pid, source.pid))
    return value


def _decode_any(profile, frame_id, data):
    """Return 'rejected', 'ignored' or 'decoded' for one frame."""
    message = profile.dbc.message_for_id(frame_id)
    if message is not None:
        try:
            message.decode(data)
        except dbc.DbcError:
            return "rejected"
        return "decoded"
    if frame_id == profile.diagnostics.response_id:
        try:
            result = obd.decode_response(profile.diagnostics, data)
        except obd.ObdError:
            return "rejected"
        return "ignored" if result is None else "decoded"
    return "ignored"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--signals", default=DEFAULT_SIGNALS)
    parser.add_argument("--profile", default=None)
    parser.add_argument("--vectors", default=DEFAULT_VECTORS)
    parser.add_argument("--quiet", action="store_true")
    arguments = parser.parse_args(argv)

    results = Results()
    try:
        dictionary = model.load_dictionary(arguments.signals)
        profile_directory = arguments.profile or os.path.join(
            DEFAULT_PROFILE_ROOT, dictionary.vehicle_profile
        )
        profile = replay.load_profile(profile_directory)
    except Exception as error:  # noqa: BLE001
        print("run_vectors: {0}".format(error), file=sys.stderr)
        return 2

    identity_path = os.path.join(arguments.vectors, IDENTITY_FILE)
    decode_path = os.path.join(arguments.vectors, DECODE_FILE)
    tombstone_path = os.path.join(arguments.vectors, TOMBSTONE_FILE)
    for path in (identity_path, decode_path, tombstone_path):
        if not os.path.exists(path):
            print("run_vectors: missing vector file {0}".format(path), file=sys.stderr)
            return 2

    try:
        run_identity_vector(identity_path, results)
        run_decode_vector(decode_path, dictionary, profile, results)
        run_identity_vector(tombstone_path, results, label="tombstone")
    except (KeyError, ValueError, TypeError) as error:
        results.fail("vector_file", "malformed vector: {0}".format(error))

    if results.failures:
        print(
            "run_vectors: FAIL - {0} passed, {1} failed".format(
                results.passed, len(results.failures)
            ),
            file=sys.stderr,
        )
        for failure in results.failures:
            print("    {0}".format(failure), file=sys.stderr)
        return 1

    if not arguments.quiet:
        print("run_vectors: OK - {0} checks passed".format(results.passed))
    return 0


if __name__ == "__main__":
    sys.exit(main())
