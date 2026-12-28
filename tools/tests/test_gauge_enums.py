"""check_gauge_enums.py, proved by breaking a copy of the sources one way at a time (D-100)."""

import json
import os
import shutil
import tempfile
import unittest

import support


class GaugeEnumCheckTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.mkdtemp()
        self.schema = os.path.join(self.temp, "schema")
        os.makedirs(self.schema)
        shutil.copy(os.path.join(support.SCHEMA_DIR, "display.proto"), self.schema)
        for name in ("gauge_styles", "gauge_catalogue"):
            shutil.copytree(os.path.join(support.SCHEMA_DIR, name), os.path.join(self.schema, name),
                            ignore=shutil.ignore_patterns("*.png", "*.svg"))

    def tearDown(self):
        shutil.rmtree(self.temp)

    def check(self, schema_dir=None):
        completed = support.run_tool("check_gauge_enums.py", "--schema-dir", schema_dir or self.schema)
        return completed.returncode, completed.stdout + completed.stderr

    def edit_json(self, relative, change):
        path = os.path.join(self.schema, relative)
        with open(path, encoding="utf-8") as handle:
            data = json.load(handle)
        change(data)
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(data, handle)

    def edit_proto(self, old, new):
        path = os.path.join(self.schema, "display.proto")
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
        self.assertIn(old, text)
        with open(path, "w", encoding="utf-8") as handle:
            handle.write(text.replace(old, new))

    def assert_fails(self, fragment):
        status, output = self.check()
        self.assertEqual(status, 1, output)
        self.assertIn(fragment, output)

    def test_the_committed_sources_pass(self):
        status, output = self.check(support.SCHEMA_DIR)
        self.assertEqual(status, 0, output)

    def test_a_style_without_an_enum_value_fails(self):
        def add(index):
            index["styles"].append(dict(index["styles"][0], style_id="chrome_bezel"))
        self.edit_json(os.path.join("gauge_styles", "index.json"), add)
        os.makedirs(os.path.join(self.schema, "gauge_styles", "chrome_bezel"))
        shutil.copy(os.path.join(self.schema, "gauge_styles", "rounded_ring", "style.json"),
                    os.path.join(self.schema, "gauge_styles", "chrome_bezel", "style.json"))
        self.assert_fails("GaugeStyle: no value for GAUGE_STYLE_CHROME_BEZEL")

    def test_an_enum_value_that_names_nothing_fails(self):
        self.edit_proto("    DISPLAY_UNIT_COUNT = 14;", "    DISPLAY_UNIT_COUNT = 14;\n    DISPLAY_UNIT_KNOTS = 15;")
        self.assert_fails("DisplayUnit: DISPLAY_UNIT_KNOTS names nothing in the sources")

    def test_a_palette_font_without_an_enum_value_fails(self):
        def change(style):
            style["palettes"][0]["font_id"] = "comic_neue_700"
        self.edit_json(os.path.join("gauge_styles", "rounded_ring", "style.json"), change)
        self.assert_fails("ValueFont: no value for VALUE_FONT_COMIC_NEUE_700")

    def test_a_reused_number_fails(self):
        self.edit_proto("    GAUGE_STYLE_FINE_LINE = 7;", "    GAUGE_STYLE_FINE_LINE = 6;")
        self.assert_fails("GaugeStyle: a number is used twice")

    def test_a_screen_with_an_unknown_unit_fails(self):
        def change(screen):
            screen["views"][0]["widgets"][0]["channels"][0]["unit"] = "knots"
        self.edit_json(os.path.join("gauge_catalogue", "screens", "01_big_dial.json"), change)
        self.assert_fails("unit 'knots' has no DisplayUnit value")


if __name__ == "__main__":
    unittest.main()
