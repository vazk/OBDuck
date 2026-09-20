#!/usr/bin/env python3
"""Vendor the nanopb runtime from the tag `versions.json` pins (D-059).

    python3 tools/vendor_nanopb.py --check      verify the vendored copy, offline
    python3 tools/vendor_nanopb.py --fetch      clone the pinned tag into the cache
    python3 tools/vendor_nanopb.py              clone if needed, then re-vendor
    python3 tools/vendor_nanopb.py --print-root print the cache path and stop

D-059 vendors the runtime - three `.c` files and their headers - into
`lib_firmware/components/nanopb`, so host and device compile byte-identical code
with no network at build time and no registry assumption to be wrong about.

Vendoring's one real failure mode is the quiet fork: someone silences a warning
in `pb_decode.c`, the copy stops being the pinned tag, and `versions.json` now
names a version this repository does not actually contain. `VENDOR.json` records
the upstream tag, commit and a SHA-256 per file; `--check` verifies them without
a network, and `tools/tests/test_nanopb.py` runs that check. Re-vendoring is this
script, never a hand-copied file.

The cache directory doubles as the generator: `tools/gen_nanopb.py` looks there
for `generator/protoc-gen-nanopb`, which is how the generator and the runtime are
guaranteed to come from one checkout of one tag. It lives under `build/`, which
is already gitignored, so nothing third-party is committed except the eight
runtime files themselves.
"""

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VERSIONS_PATH = os.path.join(REPO_ROOT, "versions.json")
COMPONENT_DIR = os.path.join(REPO_ROOT, "lib_firmware", "components", "nanopb")
MANIFEST_PATH = os.path.join(COMPONENT_DIR, "VENDOR.json")
CACHE_PARENT = os.path.join(REPO_ROOT, "build")

MANIFEST_FORMAT = "obduck/vendored-source/v1"

# The whole runtime. nanopb is designed to be dropped into a project, which is
# why D-059 calls vendoring proportionate rather than heavy-handed.
VENDORED_PATHS = {
    "include/pb.h": "pb.h",
    "include/pb_common.h": "pb_common.h",
    "include/pb_encode.h": "pb_encode.h",
    "include/pb_decode.h": "pb_decode.h",
    "src/pb_common.c": "pb_common.c",
    "src/pb_encode.c": "pb_encode.c",
    "src/pb_decode.c": "pb_decode.c",
    "LICENSE.txt": "LICENSE.txt",
}


class VendorError(Exception):
    pass


def pins():
    with open(VERSIONS_PATH, "r", encoding="utf-8") as handle:
        document = json.load(handle)
    try:
        nanopb = document["nanopb"]
        return nanopb["git_tag"], nanopb["repository"]
    except (KeyError, TypeError):
        raise VendorError("versions.json has no nanopb.git_tag / nanopb.repository pin")


def cache_root(tag):
    # Under build/, which is already gitignored: the checkout is a tool, not a dependency.
    # The only third-party bytes this repository commits are the eight vendored files.
    return os.path.join(CACHE_PARENT, "vendor", tag)


def sha256_of(path):
    with open(path, "rb") as handle:
        return hashlib.sha256(handle.read()).hexdigest()


def runtime_version(pb_h_path):
    with open(pb_h_path, "r", encoding="utf-8") as handle:
        for line in handle:
            if line.startswith("#define NANOPB_VERSION"):
                return line.split('"')[1]
    raise VendorError("{0} declares no NANOPB_VERSION".format(pb_h_path))


def fetch(tag, repository, quiet=False):
    """Clone the pinned tag into the cache. Returns the checkout path."""
    root = cache_root(tag)
    if os.path.isdir(os.path.join(root, ".git")):
        if not quiet:
            print("cache        {0} (already present)".format(os.path.relpath(root, REPO_ROOT)))
        return root

    if shutil.which("git") is None:
        raise VendorError("git is not on PATH, so the pinned tag cannot be fetched")

    os.makedirs(CACHE_PARENT, exist_ok=True)
    shutil.rmtree(root, ignore_errors=True)
    completed = subprocess.run(
        ["git", "clone", "--quiet", "--depth", "1", "--branch", tag, repository, root],
        capture_output=True,
        text=True,
        check=False,
    )
    if completed.returncode != 0:
        raise VendorError(
            "git clone of {0} at {1} failed:\n{2}".format(
                repository, tag, (completed.stderr or completed.stdout).strip()
            )
        )
    if not quiet:
        print("cloned       {0} at {1}".format(repository, tag))
    return root


def verify_checkout(root, tag):
    """Refuse a checkout that is not the pinned tag. Returns its commit."""
    described = subprocess.run(
        ["git", "-C", root, "describe", "--tags"], capture_output=True, text=True, check=False
    )
    if described.returncode != 0 or described.stdout.strip() != tag:
        raise VendorError(
            "{0} is not at {1} (git describe says '{2}')".format(
                root, tag, described.stdout.strip() or "nothing"
            )
        )

    declared = runtime_version(os.path.join(root, "pb.h"))
    if declared != tag:
        raise VendorError(
            "{0}/pb.h declares NANOPB_VERSION {1} but the tag is {2}".format(root, declared, tag)
        )

    commit = subprocess.run(
        ["git", "-C", root, "rev-parse", "HEAD"], capture_output=True, text=True, check=True
    )
    return commit.stdout.strip()


def vendor(root, tag, quiet=False):
    """Copy the runtime out of `root` and write the manifest."""
    commit = verify_checkout(root, tag)

    digests = {}
    for destination, source in sorted(VENDORED_PATHS.items()):
        source_path = os.path.join(root, source)
        if not os.path.exists(source_path):
            raise VendorError("{0} has no {1}".format(root, source))
        destination_path = os.path.join(COMPONENT_DIR, destination)
        os.makedirs(os.path.dirname(destination_path), exist_ok=True)
        shutil.copyfile(source_path, destination_path)
        digests[destination] = sha256_of(destination_path)
        if not quiet:
            print("vendored     {0}".format(
                os.path.relpath(destination_path, REPO_ROOT)
            ))

    document = {
        "format": MANIFEST_FORMAT,
        "note": (
            "Records exactly which upstream files were vendored and their SHA-256. "
            "tools/vendor_nanopb.py --check verifies every hash offline, so a local edit "
            "to a vendored file is caught instead of quietly forking this copy from the "
            "pinned tag. Do not hand-edit; regenerate with tools/vendor_nanopb.py."
        ),
        "library": "nanopb",
        "upstream": pins()[1],
        "tag": tag,
        "commit": commit,
        "license": "Zlib",
        "pin": "versions.json nanopb.git_tag",
        "upstream_paths": dict(sorted(VENDORED_PATHS.items())),
        "sha256": digests,
    }
    with open(MANIFEST_PATH, "w", encoding="utf-8") as handle:
        handle.write(json.dumps(document, indent=2) + "\n")
    if not quiet:
        print("wrote        {0}".format(os.path.relpath(MANIFEST_PATH, REPO_ROOT)))
    return document


def check(tag, quiet=False):
    """Verify the vendored copy against the manifest and the pin. Offline."""
    if not os.path.exists(MANIFEST_PATH):
        raise VendorError(
            "{0} does not exist; run tools/vendor_nanopb.py".format(
                os.path.relpath(MANIFEST_PATH, REPO_ROOT)
            )
        )
    with open(MANIFEST_PATH, "r", encoding="utf-8") as handle:
        document = json.load(handle)

    if document.get("format") != MANIFEST_FORMAT:
        raise VendorError("{0}: format must be {1}".format(MANIFEST_PATH, MANIFEST_FORMAT))

    problems = []
    if document.get("tag") != tag:
        problems.append(
            "the manifest says {0} but versions.json pins {1}".format(document.get("tag"), tag)
        )

    recorded = document.get("sha256", {})
    if sorted(recorded) != sorted(VENDORED_PATHS):
        problems.append(
            "the manifest lists {0} file(s); this script vendors {1}".format(
                len(recorded), len(VENDORED_PATHS)
            )
        )

    for relative, expected in sorted(recorded.items()):
        path = os.path.join(COMPONENT_DIR, relative)
        if not os.path.exists(path):
            problems.append("{0} is missing".format(relative))
            continue
        actual = sha256_of(path)
        if actual != expected:
            problems.append(
                "{0} was modified: sha256 {1}, manifest says {2}. A vendored file is never "
                "edited in place - fix it upstream, or re-vendor a new pinned tag.".format(
                    relative, actual[:16], expected[:16]
                )
            )

    pb_h = os.path.join(COMPONENT_DIR, "include", "pb.h")
    if os.path.exists(pb_h):
        declared = runtime_version(pb_h)
        if declared != tag:
            problems.append(
                "the vendored pb.h declares {0} but versions.json pins {1}".format(declared, tag)
            )

    if problems:
        raise VendorError(
            "vendored nanopb does not match the pin:\n    {0}".format("\n    ".join(problems))
        )
    if not quiet:
        print("vendor_nanopb: OK - {0}, {1} file(s) match the manifest".format(
            tag, len(recorded)
        ))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--check", action="store_true", help="verify only; no network")
    parser.add_argument("--fetch", action="store_true", help="clone the pinned tag and stop")
    parser.add_argument("--print-root", action="store_true", help="print the cache path")
    parser.add_argument("--quiet", action="store_true")
    arguments = parser.parse_args(argv)

    try:
        tag, repository = pins()

        if arguments.print_root:
            print(cache_root(tag))
            return 0
        if arguments.check:
            return check(tag, arguments.quiet)

        root = fetch(tag, repository, arguments.quiet)
        if arguments.fetch:
            if not arguments.quiet:
                print("root         {0}".format(os.path.relpath(root, REPO_ROOT)))
            return 0

        vendor(root, tag, arguments.quiet)
        return check(tag, arguments.quiet)
    except VendorError as error:
        print("vendor_nanopb: {0}".format(error), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
