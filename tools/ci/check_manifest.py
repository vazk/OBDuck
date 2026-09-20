#!/usr/bin/env python3
"""Verify a vendored source tree against its MANIFEST.sha256.

    python3 tools/ci/check_manifest.py lib_firmware/third_party/mbedtls/MANIFEST.sha256

The manifest is ordinary `shasum -a 256` output: one `<hex digest>  <relative path>` line per
file, with paths relative to the directory that holds the manifest. A manifest nobody runs is
a statement, not a check, so this script is what `tools/ci/host_tests.sh` and the schema test
suite execute. It fails on any of:

1. a listed file that is missing or whose bytes no longer hash to the recorded digest;
2. a file under the tree that the manifest does not list, other than the manifest itself and
   the files named with --allow (by default README.md, the one OBDuck-authored file beside it);
3. a malformed or duplicated manifest line.

Standard library only, offline, and the same on macOS, Linux and Windows, which is why it is
a script rather than a `shasum -c` invocation that behaves differently per platform.
"""

import argparse
import hashlib
import os
import sys

DIGEST_HEX_LENGTH = 64


def read_manifest(path):
    """Return {relative_path: digest} or raise ValueError describing the malformed line."""
    entries = {}
    with open(path, "r", encoding="utf-8") as handle:
        for line_number, raw in enumerate(handle, start=1):
            line = raw.rstrip("\n")
            if not line.strip():
                continue
            digest, separator, relative = line.partition("  ")
            if separator != "  ":
                # shasum's binary-mode marker is `<digest> *<path>`.
                digest, separator, relative = line.partition(" *")
            if separator == "" or len(digest) != DIGEST_HEX_LENGTH or not relative:
                raise ValueError("line {0}: not a `<sha256>  <path>` entry: {1!r}".format(line_number, line))
            try:
                int(digest, 16)
            except ValueError:
                raise ValueError("line {0}: digest is not hexadecimal: {1!r}".format(line_number, digest))
            relative = relative.strip()
            if relative in entries:
                raise ValueError("line {0}: {1} is listed twice".format(line_number, relative))
            entries[relative] = digest.lower()
    return entries


def sha256_of(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(65536), b""):
            digest.update(block)
    return digest.hexdigest()


def files_under(root):
    for directory, _, names in os.walk(root):
        for name in names:
            full = os.path.join(directory, name)
            yield os.path.relpath(full, root).replace(os.sep, "/")


def check(manifest_path, allowed):
    root = os.path.dirname(os.path.abspath(manifest_path))
    problems = []

    try:
        entries = read_manifest(manifest_path)
    except (OSError, ValueError) as error:
        return ["{0}: {1}".format(manifest_path, error)], 0

    for relative, expected in sorted(entries.items()):
        full = os.path.join(root, relative)
        if not os.path.isfile(full):
            problems.append("missing: {0}".format(relative))
            continue
        actual = sha256_of(full)
        if actual != expected:
            problems.append("modified: {0} (manifest {1}..., tree {2}...)".format(relative, expected[:12], actual[:12]))

    listed = set(entries)
    exempt = set(allowed) | {os.path.basename(manifest_path)}
    for relative in sorted(files_under(root)):
        if relative in listed or relative in exempt:
            continue
        if os.path.basename(relative) == ".DS_Store":
            continue
        problems.append("not in manifest: {0}".format(relative))

    return problems, len(entries)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("manifest", help="path to a MANIFEST.sha256 file")
    parser.add_argument(
        "--allow",
        action="append",
        default=None,
        help="a file under the tree that is expected NOT to be in the manifest; "
             "repeatable; defaults to README.md",
    )
    arguments = parser.parse_args(argv)
    allowed = arguments.allow if arguments.allow is not None else ["README.md"]

    problems, count = check(arguments.manifest, allowed)
    if problems:
        for problem in problems:
            print(problem)
        print("FAIL: {0} problem(s) against {1}".format(len(problems), arguments.manifest))
        return 1
    print("OK: {0} files verified against {1}".format(count, arguments.manifest))
    return 0


if __name__ == "__main__":
    sys.exit(main())
