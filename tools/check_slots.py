#!/usr/bin/env python3
"""CI check: signal slots are append-only (invariant 7).

Fails when a slot is renumbered, reused, deleted, un-retired, or when a signal's
name, unit, type or source changed in place — which is a rename, not an edit.
Also checks that the committed registry itself only ever grew, so a violation
cannot be laundered by regenerating the registry in the same commit.

    python3 tools/check_slots.py

Exit status is 0 when the dictionary is append-only, 1 when it is not, and 2 when
the schema itself does not load.
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from obduck_schema import lock, model

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_SIGNALS = os.path.join(REPO_ROOT, "schema", "signals.yaml")
DEFAULT_LOCK = os.path.join(REPO_ROOT, "schema", "slots.lock.json")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--signals", default=DEFAULT_SIGNALS)
    parser.add_argument("--lock", default=DEFAULT_LOCK)
    parser.add_argument(
        "--no-git",
        action="store_true",
        help="skip the check that the committed registry only grew",
    )
    parser.add_argument("--quiet", action="store_true")
    arguments = parser.parse_args(argv)

    try:
        dictionary = model.load_dictionary(arguments.signals)
        locked = lock.load(arguments.lock)
    except (model.SchemaError, lock.LockError) as error:
        print("check_slots: {0}".format(error), file=sys.stderr)
        return 2

    violations = lock.check_dictionary(dictionary, locked)

    git_checked = False
    if not arguments.no_git:
        git_violations, git_checked = lock.check_registry_against_git(arguments.lock, REPO_ROOT)
        violations += git_violations

    if violations:
        print("check_slots: FAIL — invariant 7: slots are append-only", file=sys.stderr)
        for violation in violations:
            print("    {0}".format(violation), file=sys.stderr)
        print(
            "\n    Retire the old slot and append a new one. A retired slot stays tombstoned\n"
            "    in signals.yaml forever; it is never deleted and never reused.",
            file=sys.stderr,
        )
        return 1

    if not arguments.quiet:
        print(
            "check_slots: OK — {0} slot(s) in the registry; signals.yaml has {1} active "
            "and {2} tombstoned{3}".format(
                len(locked["slots"]),
                len(dictionary.active_signals),
                len(dictionary.retired_signals),
                "" if git_checked else "; registry history not compared (no committed copy)",
            )
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
