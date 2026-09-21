#!/usr/bin/env python3
"""Generate every consumer of the signal dictionary from `schema/signals.yaml`.

    schema/signals.yaml
        -> schema/generated/sigdict_generated.h        C, for the Hub and the Gauge
        -> schema/generated/signals.ts                 TypeScript, for the Console
        -> app_console/src/display_studio/signals/generated.ts
                                                       Console-local TypeScript compilation input
        -> schema/generated/sigdict_canonical_v1.txt   the hashed artifact
        -> schema/testvectors/sigdict_identity_v1.json
        -> schema/testvectors/signal_decode_v1.json

One source of truth. `docs/01-feasibility.md` is explicit that hand-maintained
parallel definitions drift, and `CLAUDE.md` requires `schema/` to be generated
from, never edited alongside, its outputs.

Usage:

    python3 tools/gen_schema.py                 write every artifact
    python3 tools/gen_schema.py --check         fail if anything on disk is stale (CI)
    python3 tools/gen_schema.py --update-lock   append new slots to the registry

The slot registry check runs on every invocation, so a renumbered or reused slot
fails the generator itself, not only CI.
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from obduck_schema import canonical, emit_c, emit_ts, emit_vectors, lock, model, replay

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_SIGNALS = os.path.join(REPO_ROOT, "schema", "signals.yaml")
DEFAULT_OUT_DIR = os.path.join(REPO_ROOT, "schema", "generated")
DEFAULT_CONSOLE_SIGNALS = os.path.join(
    REPO_ROOT, "app_console", "src", "display_studio", "signals", "generated.ts"
)
DEFAULT_VECTORS_DIR = os.path.join(REPO_ROOT, "schema", "testvectors")
DEFAULT_LOCK = os.path.join(REPO_ROOT, "schema", "slots.lock.json")
DEFAULT_TOMBSTONE_FIXTURE = os.path.join(REPO_ROOT, "tools", "testdata", "slots", "tombstoned.yaml")
DEFAULT_PROFILE_ROOT = os.path.join(REPO_ROOT, "schema", "vehicle")

GENERATOR_COMMAND = "tools/gen_schema.py"


class Artifact:
    def __init__(self, path, text):
        self.path = path
        self.text = text


def build_arguments():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--signals", default=DEFAULT_SIGNALS)
    parser.add_argument("--profile", default=None, help="vehicle profile directory")
    parser.add_argument("--out-dir", default=DEFAULT_OUT_DIR)
    parser.add_argument(
        "--console-signals",
        default=DEFAULT_CONSOLE_SIGNALS,
        help="generated Console-local TypeScript signal dictionary",
    )
    parser.add_argument("--vectors-dir", default=DEFAULT_VECTORS_DIR)
    parser.add_argument("--lock", default=DEFAULT_LOCK)
    parser.add_argument(
        "--check",
        action="store_true",
        help="write nothing; fail if any generated artifact on disk is stale",
    )
    parser.add_argument(
        "--tombstone-fixture",
        default=DEFAULT_TOMBSTONE_FIXTURE,
        help="a dictionary with a retired slot, from which the tombstone vector is generated",
    )
    parser.add_argument(
        "--update-lock",
        action="store_true",
        help="append newly added slots to the slot registry",
    )
    parser.add_argument("--quiet", action="store_true")
    return parser


def main(argv=None):
    arguments = build_arguments().parse_args(argv)
    try:
        return run(arguments)
    except (model.SchemaError, lock.LockError, replay.ProfileError) as error:
        print("gen_schema: {0}".format(error), file=sys.stderr)
        return 2


def run(arguments):
    dictionary = model.load_dictionary(arguments.signals)
    for warning in dictionary.warnings:
        print("gen_schema: warning: {0}".format(warning), file=sys.stderr)

    profile_directory = arguments.profile or os.path.join(
        DEFAULT_PROFILE_ROOT, dictionary.vehicle_profile
    )
    profile = replay.load_profile(profile_directory)
    replay.resolve_sources(profile, dictionary)

    canonical_bytes, sha256_hex = canonical.identity(dictionary)
    canonical_text = canonical_bytes.decode("ascii")

    lock_status = _check_lock(dictionary, arguments)
    if lock_status is not None:
        return lock_status

    artifacts = [
        Artifact(os.path.join(arguments.out_dir, "sigdict_canonical_v1.txt"), canonical_text),
        Artifact(
            os.path.join(arguments.out_dir, "sigdict_generated.h"),
            emit_c.emit(dictionary, sha256_hex, GENERATOR_COMMAND),
        ),
        Artifact(
            os.path.join(arguments.out_dir, "signals.ts"),
            emit_ts.emit(dictionary, sha256_hex, GENERATOR_COMMAND),
        ),
        # The Console compiles only app_console/src. Keep its local artifact generator-owned
        # rather than maintaining a second signal list or relying on a developer's copy step.
        Artifact(
            arguments.console_signals,
            emit_ts.emit(dictionary, sha256_hex, GENERATOR_COMMAND),
        ),
    ]

    os.makedirs(arguments.out_dir, exist_ok=True)
    os.makedirs(arguments.vectors_dir, exist_ok=True)

    identity_path = os.path.join(arguments.vectors_dir, "sigdict_identity_v1.json")
    decode_path = os.path.join(arguments.vectors_dir, "signal_decode_v1.json")
    tombstone_path = os.path.join(arguments.vectors_dir, "sigdict_tombstone_v1.json")

    # D-062: the committed dictionary has no retired slot, so the tombstone form is proved
    # from a fixture. Generated and checked here, beside the identity vector, so it cannot
    # rot quietly; it does not depend on signals.yaml.
    tombstone_dictionary = model.load_dictionary(arguments.tombstone_fixture)
    tombstone_bytes, tombstone_hex = canonical.identity(tombstone_dictionary)
    tombstone_text = tombstone_bytes.decode("ascii")
    tombstone_fixture_relative = os.path.relpath(arguments.tombstone_fixture, REPO_ROOT)

    if arguments.check:
        stale = [artifact.path for artifact in artifacts if _differs(artifact)]
        stale += _check_vectors(
            identity_path, decode_path, profile, dictionary, canonical_text, sha256_hex
        )
        stale += _check_tombstone_vector(
            tombstone_path, tombstone_dictionary, tombstone_text, tombstone_hex,
            tombstone_fixture_relative
        )
        if stale:
            print(
                "gen_schema: stale generated artifacts (run tools/gen_schema.py):",
                file=sys.stderr,
            )
            for path in stale:
                print("    {0}".format(os.path.relpath(path, REPO_ROOT)), file=sys.stderr)
            return 1
        if not arguments.quiet:
            print("gen_schema: up to date; dictionary sha256 {0}".format(sha256_hex))
        return 0

    for artifact in artifacts:
        _write(artifact.path, artifact.text)
    emit_vectors.emit_identity(
        identity_path, dictionary, canonical_text, sha256_hex, GENERATOR_COMMAND
    )
    emit_vectors.emit_decode(decode_path, profile, dictionary, sha256_hex, GENERATOR_COMMAND)
    emit_vectors.emit_tombstone(
        tombstone_path, tombstone_dictionary, tombstone_text, tombstone_hex, GENERATOR_COMMAND,
        tombstone_fixture_relative
    )

    if not arguments.quiet:
        _report(dictionary, profile, sha256_hex, artifacts + [
            Artifact(identity_path, ""), Artifact(decode_path, ""), Artifact(tombstone_path, "")
        ])
    return 0


def _check_lock(dictionary, arguments):
    if arguments.update_lock:
        document = lock.build(dictionary)
        if os.path.exists(arguments.lock):
            existing = lock.load(arguments.lock)
            violations = lock.check_dictionary(dictionary, existing)
            if violations:
                _print_violations(violations)
                return 3
        lock.dump(document, arguments.lock)
        if not arguments.quiet:
            print("gen_schema: slot registry updated: {0}".format(
                os.path.relpath(arguments.lock, REPO_ROOT)
            ))
        return None

    if not os.path.exists(arguments.lock):
        print(
            "gen_schema: {0} does not exist. Create it once with "
            "'python3 tools/gen_schema.py --update-lock'.".format(
                os.path.relpath(arguments.lock, REPO_ROOT)
            ),
            file=sys.stderr,
        )
        return 3
    locked = lock.load(arguments.lock)
    violations = lock.check_dictionary(dictionary, locked)
    if violations:
        _print_violations(violations)
        return 3
    stale = lock.stale_entries(dictionary, locked)
    if stale and arguments.check:
        # Only --check fails on this. A plain generation with a stale registry is the
        # ordinary middle of an edit; --update-lock is what records it.
        print(
            "gen_schema: slot registry is stale (run tools/gen_schema.py --update-lock):",
            file=sys.stderr,
        )
        for entry in stale:
            print("    {0}".format(entry), file=sys.stderr)
        return 1
    return None


def _print_violations(violations):
    print("gen_schema: slot registry violation (invariant 7):", file=sys.stderr)
    for violation in violations:
        print("    {0}".format(violation), file=sys.stderr)
    print(
        "    Append a new slot instead. If the addition is legitimate, record it with "
        "'python3 tools/gen_schema.py --update-lock'.",
        file=sys.stderr,
    )


def _check_tombstone_vector(path, dictionary, canonical_text, sha256_hex, fixture_relative):
    import tempfile

    with tempfile.TemporaryDirectory() as directory:
        candidate = os.path.join(directory, "tombstone.json")
        text = emit_vectors.emit_tombstone(
            candidate, dictionary, canonical_text, sha256_hex, GENERATOR_COMMAND, fixture_relative
        )
    return [path] if _read(path) != text else []


def _check_vectors(identity_path, decode_path, profile, dictionary, canonical_text, sha256_hex):
    import tempfile

    stale = []
    with tempfile.TemporaryDirectory() as directory:
        candidate_identity = os.path.join(directory, "identity.json")
        candidate_decode = os.path.join(directory, "decode.json")
        identity_text = emit_vectors.emit_identity(
            candidate_identity, dictionary, canonical_text, sha256_hex, GENERATOR_COMMAND
        )
        decode_text = emit_vectors.emit_decode(
            candidate_decode, profile, dictionary, sha256_hex, GENERATOR_COMMAND
        )
    if _read(identity_path) != identity_text:
        stale.append(identity_path)
    if _read(decode_path) != decode_text:
        stale.append(decode_path)
    return stale


def _read(path):
    if not os.path.exists(path):
        return None
    with open(path, "r", encoding="utf-8") as handle:
        return handle.read()


def _differs(artifact):
    return _read(artifact.path) != artifact.text


def _write(path, text):
    # Generated artifacts stay US-ASCII. A stray non-ASCII byte in a C header or
    # a hashed canonical form is a cross-toolchain problem nobody wants to debug.
    text.encode("ascii")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text)


def _report(dictionary, profile, sha256_hex, artifacts):
    print("dictionary   {0} revision {1}".format(dictionary.name, dictionary.revision))
    print("topic        {0} (id {1})".format(dictionary.topic_name, dictionary.topic_id))
    print(
        "slots        {0} active, {1} retired".format(
            len(dictionary.active_signals), len(dictionary.retired_signals)
        )
    )
    print("profile      {0}".format(profile.profile_id))
    print("sha256       {0}".format(sha256_hex))
    if dictionary.provisional or profile.provisional:
        print("PROVISIONAL  {0}".format(dictionary.provisional_reason))
    for artifact in artifacts:
        print("wrote        {0}".format(os.path.relpath(artifact.path, REPO_ROOT)))


if __name__ == "__main__":
    sys.exit(main())
