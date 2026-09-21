"""The generated artifacts are accepted by the toolchains that consume them.

A generator that emits text nobody compiles is a generator that emits text that
does not compile. These tests skip rather than fail when a toolchain is absent,
because the host in front of you may not have both.

ESP-IDF is not installed in this environment, so the header is compiled with the
host clang instead. That proves the C is valid and warning-clean; it does not
prove anything about an ESP-IDF build.
"""

import os
import shutil
import subprocess
import tempfile
import unittest

import support

GENERATED = os.path.join(support.SCHEMA_DIR, "generated")
HEADER = os.path.join(GENERATED, "sigdict_generated.h")
TYPESCRIPT = os.path.join(GENERATED, "signals.ts")
CONSOLE_TYPESCRIPT = os.path.join(
    support.REPO_ROOT, "app_console", "src", "display_studio", "signals", "generated.ts"
)

PROBE = """
#include "sigdict_generated.h"
#include <stdio.h>

int main(void) {
    uint8_t slot = sigdict_slot_for_name("map_kpa");
    const SignalDescriptor *descriptor = sigdict_descriptor_for_slot(slot);
    printf("%s %u %s %u %d %u\\n",
           descriptor->name,
           (unsigned)descriptor->slot,
           descriptor->unit,
           (unsigned)descriptor->max_age_ms,
           (int)sigdict_group_is_stale(OBDUCK_AGE_MS_UNKNOWN, descriptor->max_age_ms),
           (unsigned)sigdict_slot_for_name("not_a_signal"));
    return 0;
}
"""


def typescript_compiler():
    # The Console owns its own build; this borrows its compiler read-only so the
    # generated file is type-checked by the same version that will consume it.
    candidate = os.path.join(support.REPO_ROOT, "app_console", "node_modules", ".bin", "tsc")
    if os.path.exists(candidate):
        return candidate
    return shutil.which("tsc")


@unittest.skipIf(shutil.which("clang") is None, "clang is not installed")
class GeneratedHeaderTests(unittest.TestCase):
    def build(self, compiler, *flags):
        with tempfile.TemporaryDirectory() as directory:
            source = os.path.join(directory, "probe.c")
            binary = os.path.join(directory, "probe")
            support.write(source, PROBE)
            compile_command = [compiler] + list(flags) + [
                "-Wall",
                "-Wextra",
                "-Werror",
                "-Wunused-const-variable",
                "-I",
                GENERATED,
                source,
                "-o",
                binary,
            ]
            completed = subprocess.run(compile_command, capture_output=True, text=True, check=False)
            self.assertEqual(completed.returncode, 0, completed.stderr)
            run = subprocess.run([binary], capture_output=True, text=True, check=False)
            self.assertEqual(run.returncode, 0, run.stderr)
            return run.stdout.strip()

    def test_compiles_as_c11_and_behaves(self):
        # map_kpa is slot 5; an unknown name resolves to SLOT_INVALID (255); the
        # stale sentinel is stale whatever the threshold.
        self.assertEqual(self.build("clang", "-std=c11"), "map_kpa 5 kPa 1500 1 255")

    @unittest.skipIf(shutil.which("clang++") is None, "clang++ is not installed")
    def test_compiles_as_cxx17(self):
        self.assertEqual(
            self.build("clang++", "-std=c++17", "-x", "c++"), "map_kpa 5 kPa 1500 1 255"
        )

    def test_uses_pragma_once(self):
        self.assertIn("#pragma once", support.read(HEADER))


@unittest.skipIf(typescript_compiler() is None, "tsc is not installed")
class GeneratedTypeScriptTests(unittest.TestCase):
    def type_check(self, source):
        completed = subprocess.run(
            [
                typescript_compiler(),
                "--noEmit",
                "--strict",
                "--target",
                "ES2020",
                "--module",
                "ES2020",
                "--moduleResolution",
                "bundler",
                source,
            ],
            capture_output=True,
            text=True,
            cwd=support.REPO_ROOT,
            check=False,
        )
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def test_schema_typescript_type_checks_under_strict(self):
        self.type_check(TYPESCRIPT)

    def test_console_typescript_type_checks_under_strict(self):
        self.type_check(CONSOLE_TYPESCRIPT)


if __name__ == "__main__":
    unittest.main()
