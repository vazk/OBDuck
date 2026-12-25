#!/usr/bin/env python3
"""Vendor ESP-IDF's SRP6a (`esp_srp`) from the pinned ESP-IDF tree (D-096).

    python3 tools/vendor_esp_srp.py --check            verify the vendored copy
    python3 tools/vendor_esp_srp.py --check --idf DIR  also compare it with an ESP-IDF tree
    python3 tools/vendor_esp_srp.py --idf DIR          copy the files again, rewrite the manifest

D-096 makes ESP-IDF's `esp_srp.c` the V1 PAKE, used unmodified on the host and on the device.
Four source files and ESP-IDF's Apache-2.0 LICENSE are copied byte for byte into
`lib_firmware/third_party/esp_srp`, and `MANIFEST.sha256` there records a SHA-256 per file,
as `lib_firmware/third_party/mbedtls` does.

`--check` runs `tools/ci/check_manifest.py` against that manifest, offline. When an ESP-IDF
tree is named with `--idf`, or `$IDF_PATH` is set, it also checks that the tree is the pinned
version (`versions.json` `esp_idf.version`) and that every vendored file is byte-identical to
the file it was copied from. A tree of another version is reported and not compared, because
a difference there says nothing about the copy.

Copying is this script, never a hand edit. The one failure vendoring invites is the quiet
fork: someone edits `esp_srp.c` to silence a warning or add a log line, and the copy stops
being Espressif's. The manifest makes that loud.
"""

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VENDOR_DIR = os.path.join(REPO_ROOT, "lib_firmware", "third_party", "esp_srp")
MANIFEST_PATH = os.path.join(VENDOR_DIR, "MANIFEST.sha256")
VERSIONS_PATH = os.path.join(REPO_ROOT, "versions.json")
CHECKER = os.path.join(REPO_ROOT, "tools", "ci", "check_manifest.py")

# Vendored path -> path inside the ESP-IDF tree. The whole of what esp_srp is: the SRP6a
# implementation, its thin mbedTLS bignum wrapper, and their two headers.
VENDORED_PATHS = {
    "include/esp_srp.h": "components/protocomm/include/crypto/srp6a/esp_srp.h",
    "src/esp_srp.c": "components/protocomm/src/crypto/srp6a/esp_srp.c",
    "src/esp_srp_mpi.c": "components/protocomm/src/crypto/srp6a/esp_srp_mpi.c",
    "src/esp_srp_mpi.h": "components/protocomm/src/crypto/srp6a/esp_srp_mpi.h",
    "LICENSE": "LICENSE",
}


def sha256_of(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(65536), b""):
            digest.update(block)
    return digest.hexdigest()


def pinned_idf_version():
    with open(VERSIONS_PATH, "r", encoding="utf-8") as handle:
        return json.load(handle)["esp_idf"]["version"]


def idf_tree_version(idf_dir):
    """Return "vX.Y.Z" read from the tree's tools/cmake/version.cmake, or None."""
    path = os.path.join(idf_dir, "tools", "cmake", "version.cmake")
    if not os.path.isfile(path):
        return None
    parts = {}
    with open(path, "r", encoding="utf-8") as handle:
        for line in handle:
            line = line.strip()
            for key in ("MAJOR", "MINOR", "PATCH"):
                prefix = "set(IDF_VERSION_{0} ".format(key)
                if line.startswith(prefix):
                    parts[key] = line[len(prefix):].rstrip(")").strip()
    if len(parts) != 3:
        return None
    return "v{0}.{1}.{2}".format(parts["MAJOR"], parts["MINOR"], parts["PATCH"])


def compare_with_idf(idf_dir):
    """Return a list of problems comparing the vendored files with `idf_dir`."""
    problems = []
    for vendored, upstream in sorted(VENDORED_PATHS.items()):
        source = os.path.join(idf_dir, upstream)
        target = os.path.join(VENDOR_DIR, vendored)
        if not os.path.isfile(source):
            problems.append("ESP-IDF tree lacks {0}".format(upstream))
            continue
        if not os.path.isfile(target):
            problems.append("vendored copy lacks {0}".format(vendored))
            continue
        if sha256_of(source) != sha256_of(target):
            problems.append("{0} differs from ESP-IDF's {1}".format(vendored, upstream))
    return problems


def write_manifest():
    lines = []
    for vendored in sorted(VENDORED_PATHS):
        lines.append("{0}  {1}\n".format(sha256_of(os.path.join(VENDOR_DIR, vendored)), vendored))
    with open(MANIFEST_PATH, "w", encoding="utf-8") as handle:
        handle.writelines(lines)


def run_check(idf_dir):
    completed = subprocess.run([sys.executable, CHECKER, MANIFEST_PATH], capture_output=True, text=True, check=False)
    sys.stdout.write(completed.stdout)
    if completed.returncode != 0:
        return 1
    if not idf_dir:
        print("No ESP-IDF tree named (--idf or $IDF_PATH): the copy was checked against its manifest only.")
        return 0
    pinned = pinned_idf_version()
    found = idf_tree_version(idf_dir)
    if found != pinned:
        print("ESP-IDF at {0} is {1}, not the pinned {2}: not compared.".format(idf_dir, found, pinned))
        return 0
    problems = compare_with_idf(idf_dir)
    for problem in problems:
        print(problem)
    if problems:
        print("FAIL: the vendored esp_srp is not ESP-IDF {0}'s".format(pinned))
        return 1
    print("OK: {0} files are byte-identical to ESP-IDF {1}".format(len(VENDORED_PATHS), pinned))
    return 0


def run_vendor(idf_dir):
    if not idf_dir:
        print("Name the ESP-IDF tree with --idf or $IDF_PATH.")
        return 2
    pinned = pinned_idf_version()
    found = idf_tree_version(idf_dir)
    if found != pinned:
        print("ESP-IDF at {0} is {1}, not the pinned {2}. Re-vendoring from another version is a D-nnn.".format(idf_dir, found, pinned))
        return 1
    for vendored, upstream in sorted(VENDORED_PATHS.items()):
        target = os.path.join(VENDOR_DIR, vendored)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        shutil.copyfile(os.path.join(idf_dir, upstream), target)
    write_manifest()
    print("Vendored {0} files from ESP-IDF {1} and rewrote {2}".format(len(VENDORED_PATHS), pinned, os.path.relpath(MANIFEST_PATH, REPO_ROOT)))
    return run_check(idf_dir)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--check", action="store_true", help="verify only; copy nothing")
    parser.add_argument("--idf", default=os.environ.get("IDF_PATH"), help="an ESP-IDF tree (default: $IDF_PATH)")
    arguments = parser.parse_args(argv)
    if arguments.check:
        return run_check(arguments.idf)
    return run_vendor(arguments.idf)


if __name__ == "__main__":
    sys.exit(main())
