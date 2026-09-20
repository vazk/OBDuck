"""The vendored mbedTLS copy on the host build (D-057).

`lib_firmware/third_party/mbedtls/MANIFEST.sha256` records a SHA-256 per vendored file, and
until this test existed nothing executed it: the nanopb copy had an executable check and the
mbedTLS copy had a manifest that a reader could run by hand. A manifest nobody runs cannot
catch the failure both vendoring READMEs warn about, a local edit that quietly forks the copy
from the pinned release.

These tests run the checker the CI scripts run, against the committed tree and against
deliberately damaged copies, so the check is proved able to fail as well as to pass.
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

import support

VENDORED = os.path.join(support.REPO_ROOT, "lib_firmware", "third_party", "mbedtls")
MANIFEST = os.path.join(VENDORED, "MANIFEST.sha256")
CHECKER = os.path.join(support.TOOLS_DIR, "ci", "check_manifest.py")


def run_checker(manifest_path):
    return subprocess.run(
        [sys.executable, CHECKER, manifest_path],
        capture_output=True,
        text=True,
        cwd=support.REPO_ROOT,
        check=False,
    )


class VendoredMbedtlsTests(unittest.TestCase):
    def test_the_committed_copy_matches_its_manifest(self):
        completed = run_checker(MANIFEST)
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)
        self.assertIn("files verified", completed.stdout)

    def test_the_readme_names_the_pinned_version(self):
        with open(os.path.join(support.REPO_ROOT, "versions.json"), "r", encoding="utf-8") as handle:
            pinned = json.load(handle)["mbedtls"]["version"]
        readme = support.read(os.path.join(VENDORED, "README.md"))
        self.assertIn(pinned, readme)

    def _damaged_copy(self):
        temporary = tempfile.mkdtemp(prefix="obduck_mbedtls_")
        self.addCleanup(shutil.rmtree, temporary, ignore_errors=True)
        copy = os.path.join(temporary, "mbedtls")
        shutil.copytree(VENDORED, copy)
        return copy

    def test_a_modified_vendored_file_fails_the_check(self):
        copy = self._damaged_copy()
        with open(os.path.join(copy, "library", "sha256.c"), "a", encoding="utf-8") as handle:
            handle.write("\n/* local edit */\n")
        completed = run_checker(os.path.join(copy, "MANIFEST.sha256"))
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("modified: library/sha256.c", completed.stdout)

    def test_a_file_missing_from_the_manifest_fails_the_check(self):
        copy = self._damaged_copy()
        support.write(os.path.join(copy, "include", "mbedtls", "extra.h"), "#pragma once\n")
        completed = run_checker(os.path.join(copy, "MANIFEST.sha256"))
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("not in manifest: include/mbedtls/extra.h", completed.stdout)

    def test_a_deleted_vendored_file_fails_the_check(self):
        copy = self._damaged_copy()
        os.remove(os.path.join(copy, "library", "hkdf.c"))
        completed = run_checker(os.path.join(copy, "MANIFEST.sha256"))
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("missing: library/hkdf.c", completed.stdout)

    def test_a_malformed_manifest_line_fails_the_check(self):
        copy = self._damaged_copy()
        with open(os.path.join(copy, "MANIFEST.sha256"), "a", encoding="utf-8") as handle:
            handle.write("not a digest  library/md.c\n")
        completed = run_checker(os.path.join(copy, "MANIFEST.sha256"))
        self.assertNotEqual(completed.returncode, 0)
        self.assertIn("not a `<sha256>  <path>` entry", completed.stdout)


if __name__ == "__main__":
    unittest.main()
