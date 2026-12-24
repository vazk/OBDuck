"""tools/check_key_material.py: D-060's search for key material.

Each test builds a throwaway repository, build directory, vector directory and secrets file,
plants one kind of key material, and checks that the search finds it, says where, and never
prints the key itself.
"""

import base64
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

import support

TOOL = os.path.join(support.TOOLS_DIR, "check_key_material.py")

PROJECT_KEY = bytes.fromhex("5f2e9c1a7b3d48e6a0c4f1925d8b7e3a1c6f0d4b9e2a7358c1f6e0b3d9a4c7e2")
VECTOR_KEY = bytes.fromhex("8d3a6f1c9e2b7d4a0f5c8e1b6a3d9f2c7e4b1a8d5f0c3e6b9a2d7f4c1e8b5a3d")
STEPPED_KEY = bytes(range(0x40, 0x60))


def git(repo, *arguments):
    subprocess.run(["git", "-C", repo] + list(arguments), check=True, capture_output=True)


class KeyMaterialTests(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.mkdtemp(prefix="obduck-keys-")
        self.repo = os.path.join(self.root, "repo")
        self.build = os.path.join(self.root, "build")
        self.vectors = os.path.join(self.root, "vectors")
        os.makedirs(self.repo)
        os.makedirs(self.vectors)
        git(self.repo, "init", "-q")
        git(self.repo, "config", "user.email", "test@example.invalid")
        git(self.repo, "config", "user.name", "test")
        self.commit("README.md", b"nothing secret here\n")

        self.secrets = os.path.join(self.root, "project.secrets.json")
        with open(self.secrets, "w", encoding="utf-8") as handle:
            json.dump({"format": "obduck-project-secrets", "version": 1,
                       "keys": {"broadcast": base64.b64encode(PROJECT_KEY).decode("ascii")}},
                      handle)
        with open(os.path.join(self.vectors, "radio_aead_v1.json"), "w", encoding="utf-8") as handle:
            json.dump({"cases": [{"key_hex": VECTOR_KEY.hex()},
                                 {"key_hex": STEPPED_KEY.hex()},
                                 {"project_id_hex": PROJECT_KEY[:16].hex()}]}, handle)

        self.image("fw_hub", b"\x00" * 64)
        self.image("protocol_bench_a", b"\x00" * 64)

    def tearDown(self):
        shutil.rmtree(self.root)

    def commit(self, name, data):
        path = os.path.join(self.repo, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as handle:
            handle.write(data)
        git(self.repo, "add", name)
        git(self.repo, "commit", "-q", "-m", "add " + name)

    def image(self, build, data):
        directory = os.path.join(self.build, build)
        os.makedirs(directory, exist_ok=True)
        with open(os.path.join(directory, "image.bin"), "wb") as handle:
            handle.write(data)

    def run_tool(self, *extra):
        completed = subprocess.run(
            [sys.executable, TOOL, "--repo", self.repo, "--build-root", self.build,
             "--vectors", self.vectors, "--secrets", self.secrets] + list(extra),
            capture_output=True, text=True, check=False)
        output = completed.stdout + completed.stderr
        for form in (PROJECT_KEY.hex(), base64.b64encode(PROJECT_KEY).decode("ascii")):
            self.assertNotIn(form, output, "the tool printed a key")
        return completed.returncode, output

    def test_a_clean_tree_passes(self):
        code, output = self.run_tool("--require-images")
        self.assertEqual(code, 0, output)
        self.assertIn("No key material found", output)

    def test_a_project_key_in_a_product_image_is_found(self):
        self.image("fw_hub", b"\x00" * 7 + PROJECT_KEY + b"\x00" * 9)
        code, output = self.run_tool()
        self.assertEqual(code, 1, output)
        self.assertIn("fw_hub", output)
        self.assertIn("project key project.secrets.json:broadcast", output)

    def test_a_project_key_in_the_bench_image_is_found(self):
        self.image("protocol_bench_a", PROJECT_KEY)
        code, output = self.run_tool()
        self.assertEqual(code, 1, output)
        self.assertIn("protocol_bench_a", output)

    def test_a_project_key_in_a_tracked_file_is_found_in_every_spelling(self):
        spellings = {
            "lower hex": PROJECT_KEY.hex().encode("ascii"),
            "upper hex": PROJECT_KEY.hex().upper().encode("ascii"),
            "base64": base64.b64encode(PROJECT_KEY),
            "unpadded base64": base64.b64encode(PROJECT_KEY).rstrip(b"="),
            "raw": PROJECT_KEY,
        }
        for spelling, data in spellings.items():
            with self.subTest(spelling=spelling):
                self.commit("fixture.txt", b"key = " + data + b"\n")
                code, output = self.run_tool()
                self.assertEqual(code, 1, output)
                self.assertIn("fixture.txt: project key", output)

    def test_a_project_key_removed_from_the_tree_is_found_in_the_history(self):
        self.commit("leak.txt", PROJECT_KEY.hex().encode("ascii"))
        git(self.repo, "rm", "-q", "leak.txt")
        git(self.repo, "commit", "-q", "-m", "remove the leak")
        code, output = self.run_tool()
        self.assertEqual(code, 1, output)
        self.assertIn("commit ", output)
        self.assertNotIn("leak.txt", output)

    def test_a_vector_key_in_a_product_image_is_found(self):
        self.image("fw_hub", b"\xff" * 3 + VECTOR_KEY)
        code, output = self.run_tool()
        self.assertEqual(code, 1, output)
        self.assertIn("test-vector key radio_aead_v1.json:key_hex", output)

    def test_a_vector_key_in_the_bench_image_is_its_test_data(self):
        self.image("protocol_bench_a", VECTOR_KEY)
        code, output = self.run_tool()
        self.assertEqual(code, 0, output)

    def test_a_stepped_vector_key_is_not_searched_for(self):
        self.image("fw_hub", STEPPED_KEY + b"\xff" * 32)
        code, output = self.run_tool()
        self.assertEqual(code, 0, output)

    def test_identifiers_are_not_keys(self):
        self.image("fw_hub", PROJECT_KEY[:16])
        code, output = self.run_tool()
        self.assertEqual(code, 0, output)

    def test_a_pem_private_key_is_found(self):
        # Joined here so this file, which the search reads too, never holds the marker whole.
        marker = b"-----BEGIN EC " + b"PRIVATE KEY-----"
        self.commit("certs/dev.pem", marker + b"\nMHcCAQEE\n")
        code, output = self.run_tool()
        self.assertEqual(code, 1, output)
        self.assertIn("certs/dev.pem: a PEM private key", output)

    def test_no_image_is_a_loud_skip_or_a_failure_when_required(self):
        shutil.rmtree(self.build)
        code, output = self.run_tool()
        self.assertEqual(code, 0, output)
        self.assertIn("SKIPPED", output)
        code, output = self.run_tool("--require-images")
        self.assertEqual(code, 1, output)


if __name__ == "__main__":
    unittest.main()
