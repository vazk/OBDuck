"""The vendored nanopb runtime and the generated .pb sources (D-059).

Three things this covers, all of which fail silently in the absence of a test:

*   **The vendored copy is still the pinned tag.** Vendoring's failure mode is the quiet
    fork - a warning silenced in `pb_decode.c`, and `versions.json` now names a version the
    repository does not contain.
*   **Nothing under the vendored or generated trees is gitignored.** A `.gitignore` rule
    that matches at any depth can swallow a whole source directory, and it has already cost
    one directory in this repository.
*   **The committed `.pb.c`/`.pb.h` carry no `pb_callback_t`.** An unbounded `bytes`,
    `string` or repeated field compiles to a callback rather than a fixed array, and the
    decoder stops being allocation-free. nanopb does this without a warning: an options file
    it cannot find produces a perfectly good header with every bound gone.

The generator itself is not required. These run against what is committed, so they work on
a clean checkout with no nanopb installed.
"""

import json
import os
import subprocess
import unittest

import support

COMPONENT = os.path.join(
    support.REPO_ROOT, "lib_firmware", "components", "nanopb"
)
MANIFEST = os.path.join(COMPONENT, "VENDOR.json")
GENERATED = os.path.join(support.SCHEMA_DIR, "generated")
GENERATED_FILES = (
    "control.pb.h", "control.pb.c", "display.pb.h", "display.pb.c", "usb.pb.h", "usb.pb.c",
    "provisioning.pb.h", "provisioning.pb.c", "admin.pb.h", "admin.pb.c",
)


def pinned_tag():
    with open(os.path.join(support.REPO_ROOT, "versions.json"), "r", encoding="utf-8") as f:
        return json.load(f)["nanopb"]["git_tag"]


class VendoredRuntimeTests(unittest.TestCase):
    def test_the_vendored_copy_matches_the_manifest_and_the_pin(self):
        completed = support.run_tool("vendor_nanopb.py", "--check")
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def test_the_manifest_records_the_pinned_tag(self):
        with open(MANIFEST, "r", encoding="utf-8") as handle:
            document = json.load(handle)
        self.assertEqual(document["tag"], pinned_tag())
        self.assertEqual(document["license"], "Zlib")
        # The licence travels with the code. Vendoring a zlib-licensed library without its
        # licence text is a distribution problem, not a tidiness one.
        self.assertTrue(os.path.exists(os.path.join(COMPONENT, "LICENSE.txt")))

    def test_the_runtime_is_three_c_files_and_their_headers(self):
        # D-059 calls vendoring proportionate because the runtime is exactly this small. If
        # that stops being true, the decision's reasoning needs revisiting.
        sources = sorted(os.listdir(os.path.join(COMPONENT, "src")))
        headers = sorted(os.listdir(os.path.join(COMPONENT, "include")))
        self.assertEqual(sources, ["pb_common.c", "pb_decode.c", "pb_encode.c"])
        self.assertEqual(headers, ["pb.h", "pb_common.h", "pb_decode.h", "pb_encode.h"])

    def test_the_vendored_header_declares_the_pinned_version(self):
        with open(os.path.join(COMPONENT, "include", "pb.h"), "r", encoding="utf-8") as f:
            text = f.read()
        self.assertIn('#define NANOPB_VERSION "{0}"'.format(pinned_tag()), text)


class GitIgnoreTests(unittest.TestCase):
    """Nothing that must be committed may be ignored."""

    def _assert_not_ignored(self, paths):
        ignored = []
        for path in paths:
            completed = subprocess.run(
                ["git", "check-ignore", "-v", path],
                cwd=support.REPO_ROOT,
                capture_output=True,
                text=True,
                check=False,
            )
            # Exit 0 means git ignores it; 1 means it does not.
            if completed.returncode == 0:
                ignored.append(completed.stdout.strip())
        self.assertEqual(
            ignored,
            [],
            "these are committed on purpose but a .gitignore rule matches them:\n"
            + "\n".join(ignored),
        )

    def test_the_vendored_runtime_is_not_ignored(self):
        paths = []
        for directory, _, names in os.walk(COMPONENT):
            for name in names:
                paths.append(os.path.relpath(os.path.join(directory, name), support.REPO_ROOT))
        self.assertTrue(paths, "the vendored nanopb directory is empty")
        self._assert_not_ignored(paths)

    def test_the_generated_schema_outputs_are_not_ignored(self):
        paths = [
            os.path.relpath(os.path.join(GENERATED, name), support.REPO_ROOT)
            for name in os.listdir(GENERATED)
        ]
        paths.append(os.path.relpath(support.LOCK, support.REPO_ROOT))
        self._assert_not_ignored(paths)


class ProtoSourceTests(unittest.TestCase):
    def test_the_proto_and_options_sources_are_ascii(self):
        # nanopb copies a .proto's comments straight into the C header, so one typographic
        # dash or section sign in a comment lands in a file two toolchains compile. That is
        # the cross-toolchain problem gen_schema.py already refuses to create in its own
        # output; the fix belongs at the source, where the diff makes sense, not 40 KB into
        # a generated header.
        for name in sorted(os.listdir(support.SCHEMA_DIR)):
            if not name.endswith((".proto", ".options")):
                continue
            with open(os.path.join(support.SCHEMA_DIR, name), "rb") as handle:
                data = handle.read()
            try:
                data.decode("ascii")
            except UnicodeDecodeError as error:
                context = data[max(0, error.start - 40):error.start + 20]
                self.fail(
                    "{0} is not US-ASCII at byte {1}: ...{2}... Use 'section' for a section "
                    "sign and '-' for a dash.".format(name, error.start, context)
                )


class GeneratedSourceTests(unittest.TestCase):
    def test_every_generated_file_is_committed(self):
        for name in GENERATED_FILES:
            self.assertTrue(
                os.path.exists(os.path.join(GENERATED, name)),
                "{0} is missing; run python3 tools/gen_nanopb.py".format(name),
            )

    def test_no_generated_field_decodes_through_a_callback(self):
        # The RT-path requirement, measured on the committed output rather than trusted.
        for name in GENERATED_FILES:
            if not name.endswith(".pb.h"):
                continue
            text = support.read(os.path.join(GENERATED, name))
            self.assertNotIn(
                "pb_callback_t",
                text,
                "{0} has at least one unbounded field. Every bytes, string and repeated "
                "field needs a max_size or max_count in the matching .options.".format(name),
            )

    def test_the_generated_header_names_the_pinned_generator(self):
        text = support.read(os.path.join(GENERATED, "control.pb.h"))
        self.assertIn(pinned_tag(), text)

    def test_the_generated_sources_are_not_hand_edited(self):
        # gen_nanopb.py --check is the real staleness gate, but it needs a generator. This
        # is the part that works on any clean checkout: the banner nanopb writes must still
        # be there, so nobody has retyped one of these by hand.
        for name in GENERATED_FILES:
            text = support.read(os.path.join(GENERATED, name))
            self.assertIn("Automatically generated nanopb", text, name)


if __name__ == "__main__":
    unittest.main()
