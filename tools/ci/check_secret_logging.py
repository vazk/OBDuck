#!/usr/bin/env python3
"""Refuse a build whose compiled esp_srp still carries its debug logging (D-096).

    python3 tools/ci/check_secret_logging.py build/host
    python3 tools/ci/check_secret_logging.py build/idf_compile_check

At debug log level ESP-IDF's `esp_srp.c` prints the setup code ("Username: %s | Passphrase:
%s"), the private exponent b, x and S. The srp6a component compiles those calls out on both
builds (lib_firmware/components/srp6a/CMakeLists.txt). This script proves it did: it finds every
object compiled from esp_srp.c under the build directory given and fails if one contains a
format string of the debug logging. A format string that survives compilation is one a log
level change can print.

It fails as well when it finds no such object, because a check that matched nothing would pass
for a build that never compiled esp_srp. Standard library only.
"""

import os
import sys

OBJECT_NAMES = ("esp_srp.c.o", "esp_srp.c.obj")

# Format strings of esp_srp.c's debug-level calls, one per secret they print.
FORBIDDEN = (b"Passphrase", b"Username: %s", b"AMK ->", b"Salt ->")


def objects_under(root):
    for directory, _, names in os.walk(root):
        for name in names:
            if name in OBJECT_NAMES:
                yield os.path.join(directory, name)


def main(argv=None):
    arguments = sys.argv[1:] if argv is None else argv
    if len(arguments) != 1:
        print("usage: check_secret_logging.py <build directory>")
        return 2
    root = arguments[0]
    found = sorted(objects_under(root))
    if not found:
        print("FAIL: no object compiled from esp_srp.c under {0}".format(root))
        return 1
    problems = []
    for path in found:
        with open(path, "rb") as handle:
            content = handle.read()
        for needle in FORBIDDEN:
            if needle in content:
                problems.append("{0} contains {1!r}".format(path, needle.decode("ascii")))
    for problem in problems:
        print(problem)
    if problems:
        print("FAIL: esp_srp was compiled with its debug logging, which prints the setup code and key material (D-096)")
        return 1
    print("OK: {0} esp_srp object(s) under {1} carry no debug logging".format(len(found), root))
    return 0


if __name__ == "__main__":
    sys.exit(main())
