"""gen_gauge_fonts.py --check: the committed bitmap fonts against style.json and their manifest (GV7)."""

import json
import os
import shutil
import tempfile
import unittest

import support

FONTS_DIR = os.path.join(support.REPO_ROOT, "lib_firmware", "components", "gauge_render", "fonts")


class GaugeFontsCheckTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.mkdtemp()
        schema = os.path.join(self.temp, "schema")
        os.makedirs(os.path.join(schema, "gauge_styles", "rounded_ring"))
        os.makedirs(os.path.join(schema, "gauge_styles", "_system"))
        shutil.copy(os.path.join(support.SCHEMA_DIR, "display.proto"), schema)
        shutil.copy(os.path.join(support.SCHEMA_DIR, "gauge_styles", "rounded_ring", "style.json"),
                    os.path.join(schema, "gauge_styles", "rounded_ring"))
        shutil.copy(os.path.join(support.SCHEMA_DIR, "gauge_styles", "_system", "system.json"),
                    os.path.join(schema, "gauge_styles", "_system"))
        self.fonts = os.path.join(self.temp, "fonts")
        shutil.copytree(FONTS_DIR, self.fonts)

    def tearDown(self):
        shutil.rmtree(self.temp)

    def check(self):
        # No converter: the offline half only, which is what CI without Node runs.
        completed = support.run_tool(os.path.join("fonts", "gen_gauge_fonts.py"), "--check", "--repo", self.temp,
                                     "--out-dir", self.fonts, "--converter", os.path.join(self.temp, "none"))
        return completed.returncode, completed.stdout + completed.stderr

    def test_the_committed_fonts_match_their_manifest_and_style_json(self):
        status, output = self.check()
        self.assertEqual(status, 0, output)
        self.assertIn("SKIPPED", output)

    def test_a_font_edited_by_hand_fails(self):
        path = os.path.join(self.fonts, "obduck_value_nunito_800_44.c")
        with open(path, "a", encoding="utf-8") as handle:
            handle.write("/* edited */\n")
        status, output = self.check()
        self.assertEqual(status, 1, output)
        self.assertIn("obduck_value_nunito_800_44.c differs from the SHA-256", output)

    def test_a_palette_face_the_fonts_lack_fails(self):
        path = os.path.join(self.temp, "schema", "gauge_styles", "rounded_ring", "style.json")
        with open(path, encoding="utf-8") as handle:
            style = json.load(handle)
        style["palettes"][1]["font_id"] = "oswald_500"
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(style, handle)
        status, output = self.check()
        self.assertEqual(status, 1, output)
        self.assertIn("obduck_value_oswald_500_140.c", output)
        self.assertIn("obduck_value_outfit_500_140.c, which no drawn style asks for", output)

    def test_a_changed_value_step_fails(self):
        path = os.path.join(self.temp, "schema", "gauge_styles", "rounded_ring", "style.json")
        with open(path, encoding="utf-8") as handle:
            style = json.load(handle)
        style["type"]["value_font"]["steps_px"] = [140, 96, 44]
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(style, handle)
        status, output = self.check()
        self.assertEqual(status, 1, output)
        self.assertIn("at 96 px", output)

    def test_a_stray_file_fails(self):
        with open(os.path.join(self.fonts, "extra.c"), "w", encoding="utf-8") as handle:
            handle.write("\n")
        status, output = self.check()
        self.assertEqual(status, 1, output)
        self.assertIn("extra.c is not in the manifest", output)


if __name__ == "__main__":
    unittest.main()
