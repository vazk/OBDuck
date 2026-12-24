#!/usr/bin/env python3
"""Search the source tree, its history and the firmware images for key material (D-060).

    python3 tools/check_key_material.py
    python3 tools/check_key_material.py --secrets ~/.obduck/bench/project.secrets.json

`MVP-PLAN.md` step 7's exit: "a search of the source tree and build outputs for key material
finds none, because none was ever committed." D-060 removed the development-key build flavour,
so there is no known development key to grep for. What can be searched for is every key that
does exist:

* **Real project keys**, from the Console's `*.secrets.json` files: by default every one under
  `~/.obduck`, where the bench project lives. None may appear in a tracked file, in any commit
  of the history, or in a firmware image, whether raw, as hex or as base64.
* **The test vectors' keys.** Committing those is what they are for, but no product image may
  hold one. A device carrying a published key as a default is the hazard D-060 removed. A
  vector key whose bytes step by a constant (all `0xFF`, `00 01 02 ...`, ASCII `@AB...`) is not
  searched for: erased flash, padding and character tables hold those, so a match says nothing.
  The protocol bench is exempt from this one search, because it runs the vector classes on the
  board and carries the vectors as test data. It is still searched for project keys.

It also refuses a PEM private key in any tracked file.

The ESP-NOW PMK is not key material. D-076 makes it a public protocol constant, so it is not
in either list.

It never prints a key. A finding names the secret by its label in the secrets file, or by the
vector file and field it came from.
"""

import argparse
import base64
import glob
import json
import os
import re
import subprocess
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_VECTORS = os.path.join(REPO_ROOT, "schema", "testvectors")
DEFAULT_SECRETS_ROOT = os.path.expanduser("~/.obduck")

# The firmware build directories tools/ci/build_firmware.sh writes. build/host* holds host test
# programs, which read the vectors at run time and are not firmware. The compile check links
# every shippable shared component, so a component that embeds a key shows there even before a
# product uses it.
PRODUCT_BUILDS = ("fw_hub", "fw_gauge", "fw_bridge", "idf_compile_check")
BENCH_BUILDS = ("protocol_bench_a", "protocol_bench_b")

# A vector field holds a key when its name says so. Device IDs, nonces, salts and hashes are
# public values and are left out on purpose.
KEY_FIELD = re.compile(r"(key|root|lmk|prk|ctl_(low|high)_to_(low|high)|join_proof).*_hex$")
KEY_SIZES = (16, 32)

PEM_PRIVATE_KEY = re.compile(rb"-----BEGIN ([A-Z0-9]+ )?PRIVATE KEY-----")


class Secret:
    def __init__(self, label, value):
        self.label = label
        self.value = value

    def text_forms(self):
        """The spellings a key takes in a text file."""
        encoded = base64.b64encode(self.value)
        url = base64.urlsafe_b64encode(self.value)
        return {
            self.value.hex().encode("ascii"),
            self.value.hex().upper().encode("ascii"),
            encoded,
            encoded.rstrip(b"="),
            url,
            url.rstrip(b"="),
        }


def load_secrets(paths):
    secrets = []
    for path in paths:
        with open(path, "r", encoding="utf-8") as handle:
            document = json.load(handle)
        keys = document.get("keys", {})
        for label, text in sorted(keys.items()):
            try:
                value = base64.b64decode(text, validate=True)
            except ValueError:
                value = text.encode("utf-8")
            if len(value) < 16:
                continue
            secrets.append(Secret("{0}:{1}".format(os.path.basename(path), label), value))
    return secrets


def find_secrets_files(root):
    if not os.path.isdir(root):
        return []
    return sorted(glob.glob(os.path.join(root, "**", "*.secrets.json"), recursive=True))


def is_progression(raw):
    """Bytes that step by a constant, modulo 256: all 0xFF, 00 01 02 ..., 40 41 42 ..."""
    step = (raw[1] - raw[0]) % 256
    return all((raw[index + 1] - raw[index]) % 256 == step for index in range(len(raw) - 1))


def load_vector_keys(directory):
    keys = []

    def walk(value, field, source):
        if isinstance(value, dict):
            for name, inner in value.items():
                walk(inner, name, source)
        elif isinstance(value, list):
            for inner in value:
                walk(inner, field, source)
        elif isinstance(value, str) and field and KEY_FIELD.search(field):
            try:
                raw = bytes.fromhex(value)
            except ValueError:
                return
            if len(raw) in KEY_SIZES and not is_progression(raw):
                keys.append(Secret("{0}:{1}".format(source, field), raw))

    for path in sorted(glob.glob(os.path.join(directory, "*.json"))):
        with open(path, "r", encoding="utf-8") as handle:
            walk(json.load(handle), None, os.path.basename(path))
    unique = {}
    for key in keys:
        unique.setdefault(key.value, key)
    labelled = []
    for index, key in enumerate(unique.values()):
        labelled.append(Secret("{0} #{1}".format(key.label, index + 1), key.value))
    return labelled


def tracked_files(repo):
    listed = subprocess.run(["git", "-C", repo, "ls-files", "-z"], capture_output=True,
                            check=True).stdout
    return [name.decode("utf-8") for name in listed.split(b"\0") if name]


def firmware_images(build_root, names):
    images = []
    for name in names:
        directory = os.path.join(build_root, name)
        for pattern in ("*.bin", "*.elf"):
            images.extend(glob.glob(os.path.join(directory, "**", pattern), recursive=True))
    return sorted(images)


def read(path):
    with open(path, "rb") as handle:
        return handle.read()


def search_tree(repo, secrets, findings):
    files = tracked_files(repo)
    for name in files:
        path = os.path.join(repo, name)
        if not os.path.isfile(path):
            continue
        data = read(path)
        if PEM_PRIVATE_KEY.search(data):
            findings.append("{0}: a PEM private key".format(name))
        for secret in secrets:
            if secret.value in data or any(form in data for form in secret.text_forms()):
                findings.append("{0}: project key {1}".format(name, secret.label))
    return len(files)


def search_history(repo, secrets, findings):
    for secret in secrets:
        for form in sorted(secret.text_forms()):
            commits = subprocess.run(
                ["git", "-C", repo, "log", "--all", "--format=%h", "-S", form.decode("ascii")],
                capture_output=True, check=True, text=True).stdout.split()
            for commit in commits:
                findings.append("commit {0}: project key {1}".format(commit, secret.label))


def search_images(images, keys, kind, findings):
    for path in images:
        data = read(path)
        for key in keys:
            if key.value in data:
                findings.append("{0}: {1} {2}".format(path, kind, key.label))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--repo", default=REPO_ROOT)
    parser.add_argument("--vectors", default=DEFAULT_VECTORS)
    parser.add_argument("--build-root", default=os.path.join(REPO_ROOT, "build"))
    parser.add_argument("--secrets", action="append", default=None,
                        help="a Console *.secrets.json file; default: every one under ~/.obduck")
    parser.add_argument("--secrets-root", default=DEFAULT_SECRETS_ROOT)
    parser.add_argument("--require-images", action="store_true",
                        help="fail, rather than skip, when no firmware image has been built")
    arguments = parser.parse_args(argv)

    secrets_files = (arguments.secrets if arguments.secrets is not None
                     else find_secrets_files(arguments.secrets_root))
    secrets = load_secrets(secrets_files)
    vector_keys = load_vector_keys(arguments.vectors)
    products = firmware_images(arguments.build_root, PRODUCT_BUILDS)
    benches = firmware_images(arguments.build_root, BENCH_BUILDS)
    images = products + benches

    findings = []
    file_count = search_tree(arguments.repo, secrets, findings)
    if secrets:
        search_history(arguments.repo, secrets, findings)
    search_images(images, secrets, "project key", findings)
    search_images(products, vector_keys, "test-vector key", findings)

    print("Searched {0} tracked files for PEM private keys and {1} project keys from {2} "
          "secrets file(s)".format(file_count, len(secrets), len(secrets_files)))
    if secrets:
        print("Searched every commit's changes for the project keys as hex and base64")
    else:
        print("No project secrets file found: the tree was searched for PEM keys only, and the "
              "history was not searched")
    print("Searched {0} firmware image(s) for the project keys, and the {1} product image(s) "
          "among them for {2} test-vector keys".format(len(images), len(products),
                                                       len(vector_keys)))

    if findings:
        for finding in findings:
            print("FOUND " + finding)
        print("Key material found (D-060). Remove it, and treat any project key found as "
              "published: rotate it.")
        return 1
    if not products:
        message = "SKIPPED: no firmware image under {0}; build the firmware first".format(
            arguments.build_root)
        print(message)
        return 1 if arguments.require_images else 0
    print("No key material found")
    return 0


if __name__ == "__main__":
    sys.exit(main())
