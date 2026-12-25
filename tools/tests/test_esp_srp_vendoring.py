"""The vendored ESP-IDF SRP6a (D-096) and the check that its debug logging is compiled out.

`lib_firmware/third_party/esp_srp` is four ESP-IDF v5.5.5 files and ESP-IDF's LICENSE, byte for
byte. These tests run the checks CI runs against the committed copy and against deliberately
damaged ones, so each check is proved able to fail as well as to pass: the manifest, the
comparison with an ESP-IDF tree, and the refusal of an esp_srp object that still carries the
format strings that print the setup code.
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

import support

VENDORED = os.path.join(support.REPO_ROOT, "lib_firmware", "third_party", "esp_srp")
VENDOR_SCRIPT = os.path.join(support.TOOLS_DIR, "vendor_esp_srp.py")
LOGGING_CHECK = os.path.join(support.TOOLS_DIR, "ci", "check_secret_logging.py")
CHECKER = os.path.join(support.TOOLS_DIR, "ci", "check_manifest.py")


def run(*command):
    environment = dict(os.environ)
    environment.pop("IDF_PATH", None)
    return subprocess.run([sys.executable] + list(command), capture_output=True, text=True,
                          cwd=support.REPO_ROOT, check=False, env=environment)


class VendoredEspSrpTests(unittest.TestCase):
    def test_the_committed_copy_matches_its_manifest(self):
        completed = run(VENDOR_SCRIPT, "--check")
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)
        self.assertIn("5 files verified", completed.stdout)

    def test_the_manifest_lists_the_four_sources_and_the_license(self):
        with open(os.path.join(VENDORED, "MANIFEST.sha256"), "r", encoding="utf-8") as handle:
            listed = sorted(line.split("  ", 1)[1].strip() for line in handle if line.strip())
        self.assertEqual(listed, ["LICENSE", "include/esp_srp.h", "src/esp_srp.c", "src/esp_srp_mpi.c", "src/esp_srp_mpi.h"])

    def test_a_local_edit_fails_the_check(self):
        temporary = tempfile.mkdtemp(prefix="obduck_esp_srp_")
        self.addCleanup(shutil.rmtree, temporary, ignore_errors=True)
        copy = os.path.join(temporary, "esp_srp")
        shutil.copytree(VENDORED, copy)
        with open(os.path.join(copy, "src", "esp_srp.c"), "a", encoding="utf-8") as handle:
            handle.write("\n/* a quiet fork */\n")
        completed = run(CHECKER, os.path.join(copy, "MANIFEST.sha256"))
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("modified: src/esp_srp.c", completed.stdout)

    def test_a_tree_of_the_pinned_version_with_another_file_fails_the_comparison(self):
        with open(os.path.join(support.REPO_ROOT, "versions.json"), "r", encoding="utf-8") as handle:
            pinned = json.load(handle)["esp_idf"]["version"]
        major, minor, patch = pinned.lstrip("v").split(".")
        temporary = tempfile.mkdtemp(prefix="obduck_fake_idf_")
        self.addCleanup(shutil.rmtree, temporary, ignore_errors=True)
        support.write(os.path.join(temporary, "tools", "cmake", "version.cmake"),
                      "set(IDF_VERSION_MAJOR {0})\nset(IDF_VERSION_MINOR {1})\nset(IDF_VERSION_PATCH {2})\n".format(major, minor, patch))
        sources = {
            "components/protocomm/include/crypto/srp6a/esp_srp.h": "include/esp_srp.h",
            "components/protocomm/src/crypto/srp6a/esp_srp.c": "src/esp_srp.c",
            "components/protocomm/src/crypto/srp6a/esp_srp_mpi.c": "src/esp_srp_mpi.c",
            "components/protocomm/src/crypto/srp6a/esp_srp_mpi.h": "src/esp_srp_mpi.h",
            "LICENSE": "LICENSE",
        }
        for upstream, vendored in sources.items():
            target = os.path.join(temporary, upstream)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            shutil.copyfile(os.path.join(VENDORED, vendored), target)
        identical = run(VENDOR_SCRIPT, "--check", "--idf", temporary)
        self.assertEqual(identical.returncode, 0, identical.stdout)
        self.assertIn("byte-identical", identical.stdout)
        with open(os.path.join(temporary, "components/protocomm/src/crypto/srp6a/esp_srp_mpi.c"), "a", encoding="utf-8") as handle:
            handle.write("\n")
        different = run(VENDOR_SCRIPT, "--check", "--idf", temporary)
        self.assertNotEqual(different.returncode, 0)
        self.assertIn("src/esp_srp_mpi.c differs", different.stdout)


class SecretLoggingCheckTests(unittest.TestCase):
    def _build_dir(self, content):
        temporary = tempfile.mkdtemp(prefix="obduck_srp_build_")
        self.addCleanup(shutil.rmtree, temporary, ignore_errors=True)
        if content is not None:
            path = os.path.join(temporary, "srp6a", "esp_srp.c.obj")
            os.makedirs(os.path.dirname(path))
            with open(path, "wb") as handle:
                handle.write(content)
        return temporary

    def test_an_object_without_the_debug_strings_passes(self):
        completed = run(LOGGING_CHECK, self._build_dir(b"\x7fELF E (%s) Failed to calculate x"))
        self.assertEqual(completed.returncode, 0, completed.stdout)

    def test_an_object_with_the_passphrase_format_fails(self):
        completed = run(LOGGING_CHECK, self._build_dir(b"\x7fELF Username: %s | Passphrase: %s | Passphrase length: %d"))
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("Passphrase", completed.stdout)

    def test_a_build_without_esp_srp_fails(self):
        completed = run(LOGGING_CHECK, self._build_dir(None))
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("no object compiled from esp_srp.c", completed.stdout)


if __name__ == "__main__":
    unittest.main()
