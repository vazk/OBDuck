"""ESP-IDF component-manager pins agree with versions.json.

versions.json is the single source of truth for pinned versions, but the ESP-IDF component
manager reads an application's `idf_component.yml` and cannot read versions.json. A managed
component therefore has its version written twice. These tests make the copy checkable: every
versions.json entry that names a `manifest` must find its component in that manifest at the
same exact version, and every dependency a manifest declares must be pinned exactly and
recorded in versions.json.

The manifest format is the small subset the repository writes - a `dependencies:` map of
`name: "spec"` lines - read without a YAML library so the test needs nothing installed.
"""

import json
import os
import re
import unittest

import support

VERSIONS_PATH = os.path.join(support.REPO_ROOT, "versions.json")
DEPENDENCY_LINE = re.compile(r'^\s{2}([A-Za-z0-9_./-]+):\s*"([^"]*)"\s*$')


def read_manifest_dependencies(path):
    dependencies = {}
    in_dependencies = False
    with open(path, encoding="utf-8") as handle:
        for line in handle:
            if line.startswith("#") or not line.strip():
                continue
            if not line.startswith(" "):
                in_dependencies = line.strip() == "dependencies:"
                continue
            if not in_dependencies or line.strip().startswith("#"):
                continue
            match = DEPENDENCY_LINE.match(line.rstrip("\n"))
            if match is None:
                raise AssertionError(f"{path}: cannot read dependency line {line!r}")
            dependencies[match.group(1)] = match.group(2)
    return dependencies


def manifest_pins():
    """Every (versions.json key, entry) pair, once per manifest the entry names.

    A component used by more than one application lists them all under "manifests"; every
    manifest it names must carry the same exact version, which is the only way two
    applications can be kept from drifting apart on one dependency.
    """
    with open(VERSIONS_PATH, encoding="utf-8") as handle:
        versions = json.load(handle)
    pins = []
    for key, entry in versions.items():
        if not isinstance(entry, dict) or "manifest" not in entry:
            continue
        for manifest in entry.get("manifests", [entry["manifest"]]):
            pins.append((key, {**entry, "manifest": manifest}))
    return pins


class ManifestPinTests(unittest.TestCase):
    def test_some_versions_entry_names_a_manifest(self):
        # Guards the other tests against passing vacuously.
        self.assertTrue(manifest_pins())

    def test_every_manifest_pin_matches_versions_json_exactly(self):
        for key, entry in manifest_pins():
            with self.subTest(pin=key):
                path = os.path.join(support.REPO_ROOT, entry["manifest"])
                dependencies = read_manifest_dependencies(path)
                self.assertIn(entry["component"], dependencies)
                self.assertEqual(dependencies[entry["component"]], "==" + entry["version"])

    def test_every_managed_dependency_is_pinned_and_recorded(self):
        recorded = {
            (entry["manifest"], entry["component"]) for _key, entry in manifest_pins()
        }
        manifests = {entry["manifest"] for _key, entry in manifest_pins()}
        for manifest in sorted(manifests):
            dependencies = read_manifest_dependencies(os.path.join(support.REPO_ROOT, manifest))
            for name, spec in dependencies.items():
                if name == "idf":
                    continue
                with self.subTest(manifest=manifest, component=name):
                    self.assertTrue(spec.startswith("=="), f"{name} is not pinned exactly: {spec}")
                    self.assertIn((manifest, name), recorded)

    def test_tinyusb_is_the_hubs_alone(self):
        # D-070: the Gauge carries the product protocol on the S3's built-in USB-Serial-JTAG
        # port, which is what keeps it flashable without buttons. TinyUSB in the Gauge's manifest
        # would take that port's PHY away again, and it would still build.
        with open(VERSIONS_PATH, encoding="utf-8") as handle:
            versions = json.load(handle)
        gauge_dependencies = read_manifest_dependencies(
            os.path.join(support.REPO_ROOT, "fw_gauge/main/idf_component.yml")
        )
        for key in ("espressif_esp_tinyusb", "espressif_tinyusb"):
            with self.subTest(key=key):
                self.assertEqual(
                    versions[key].get("manifests", [versions[key]["manifest"]]),
                    ["fw_hub/main/idf_component.yml"],
                )
                self.assertNotIn(versions[key]["component"], gauge_dependencies)

    def test_the_gauge_display_stack_is_pinned_in_its_manifest(self):
        gauge_manifest = "fw_gauge/main/idf_component.yml"
        recorded = {
            entry["component"] for _key, entry in manifest_pins()
            if entry["manifest"] == gauge_manifest
        }
        for component in (
            "lvgl/lvgl",
            "espressif/esp_lcd_sh8601",
            "espressif/cmake_utilities",
            "espressif/esp_lcd_touch_ft5x06",
            "espressif/esp_lcd_touch",
        ):
            with self.subTest(component=component):
                self.assertIn(component, recorded)

    def test_the_host_lvgl_tarball_is_the_one_versions_json_pins(self):
        # gauge_render's host build (GV7) downloads LVGL by URL and hash. Both live in its CMake
        # file, which cannot read this one, so the two must say the same.
        with open(VERSIONS_PATH, encoding="utf-8") as handle:
            source = json.load(handle)["lvgl_lvgl"]["host_source"]
        cmake = os.path.join(support.REPO_ROOT, "lib_firmware", "components", "gauge_render", "host", "lvgl.cmake")
        with open(cmake, encoding="utf-8") as handle:
            text = handle.read()
        self.assertIn('set(OBDUCK_LVGL_URL "%s")' % source["url"], text)
        self.assertIn('set(OBDUCK_LVGL_SHA256 "%s")' % source["sha256"], text)


if __name__ == "__main__":
    unittest.main()
