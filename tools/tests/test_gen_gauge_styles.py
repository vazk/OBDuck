"""gen_gauge_styles.py, proved by breaking a copy of the style sources one way at a time (GV5)."""

import json
import os
import shutil
import tempfile
import unittest

import support

CONSOLE_STYLES = os.path.join(
    support.REPO_ROOT, "app_console", "src", "display_studio", "preview", "gauge_styles_generated.ts"
)


def ignore_images(directory, names):
    # The golden PNGs and the kinds' SVGs are not inputs; _system's SVGs are.
    ignored = [n for n in names if n.endswith(".png")]
    if os.path.basename(directory) == "kinds":
        ignored += [n for n in names if n.endswith(".svg")]
    return ignored


class GaugeStyleTablesTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.mkdtemp()
        self.schema = os.path.join(self.temp, "schema")
        os.makedirs(os.path.join(self.schema, "generated"))
        shutil.copy(os.path.join(support.SCHEMA_DIR, "display.proto"), self.schema)
        for name in ("gauge_styles", "gauge_catalogue"):
            shutil.copytree(os.path.join(support.SCHEMA_DIR, name), os.path.join(self.schema, name), ignore=ignore_images)
        for name in ("gauge_styles_generated.hpp", "gauge_styles.ts"):
            shutil.copy(os.path.join(support.SCHEMA_DIR, "generated", name), os.path.join(self.schema, "generated"))
        # Always passed, so no run here can write the Console's own copy.
        self.console_styles = os.path.join(self.temp, "console", "gauge_styles_generated.ts")
        os.makedirs(os.path.dirname(self.console_styles))
        shutil.copy(CONSOLE_STYLES, self.console_styles)

    def tearDown(self):
        shutil.rmtree(self.temp)

    def run_generator(self, *extra):
        completed = support.run_tool(
            "gen_gauge_styles.py", "--schema-dir", self.schema, "--console-styles", self.console_styles, *extra)
        return completed.returncode, completed.stdout + completed.stderr

    def edit_style(self, change, style_id="rounded_ring"):
        path = os.path.join(self.schema, "gauge_styles", style_id, "style.json")
        with open(path, encoding="utf-8") as handle:
            data = json.load(handle)
        change(data)
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(data, handle, indent=1)

    def assert_check_fails(self, status_wanted, fragment):
        status, output = self.run_generator("--check")
        self.assertEqual(status, status_wanted, output)
        self.assertIn(fragment, output)

    def test_the_committed_outputs_are_current(self):
        completed = support.run_tool("gen_gauge_styles.py", "--check")
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def test_a_copy_of_the_sources_checks_clean(self):
        status, output = self.run_generator("--check")
        self.assertEqual(status, 0, output)

    def test_a_changed_geometry_ratio_makes_the_tables_stale(self):
        def change(style):
            style["kinds"]["dial"]["geometry"]["track_width_ratio"] = 0.09
        self.edit_style(change)
        self.assert_check_fails(1, "stale: gauge_styles_generated.hpp, gauge_styles.ts, gauge_styles_generated.ts")

    def test_a_changed_colour_in_another_style_makes_the_tables_stale(self):
        def change(style):
            role = style["palettes"][0]["roles"]["accent"]
            role["hex"], role["rgb565"] = "#FF0000", "0xF800"
        self.edit_style(change, "fine_line")
        self.assert_check_fails(1, "stale")

    def test_a_wrong_rgb565_fails(self):
        def change(style):
            style["palettes"][1]["roles"]["track"]["rgb565"] = "0x1234"
        self.edit_style(change)
        self.assert_check_fails(2, "soft_slate track: rgb565 '0x1234' does not match")

    def test_a_blend_that_does_not_match_its_rule_fails(self):
        def change(style):
            style["palettes"][0]["blends"]["warning_band"]["hex"] = "#AF820E"
        self.edit_style(change)
        self.assert_check_fails(2, "blend warning_band")

    def test_an_unknown_colour_rule_fails(self):
        def change(style):
            style["kinds"]["bar"]["draw_order"][0]["color"] = "chrome"
        self.edit_style(change)
        self.assert_check_fails(2, "'chrome' is not a role")

    def test_a_missing_kind_fails(self):
        def change(style):
            del style["kinds"]["xy"]
        self.edit_style(change, "tick_scale")
        self.assert_check_fails(2, "tick_scale: kinds ['xy'] are missing")

    def test_two_scales_for_one_value_font_fail(self):
        # A bundle carries the font and not the palette, so a font's scale must be one number.
        def change(style):
            self.assertEqual(style["palettes"][2]["font_id"], "bebas_neue_400")
            style["palettes"][2]["value_scale"] = 1.0
        self.edit_style(change, "flat_block")
        self.assert_check_fails(2, "font bebas_neue_400 has value_scale")

    def test_size_steps_out_of_order_fail(self):
        def change(style):
            style["kinds"]["dial"]["size_steps"].reverse()
        self.edit_style(change)
        self.assert_check_fails(2, "size steps must be in descending order")

    def test_a_numeral_glyph_the_value_subset_lacks_fails(self):
        # needle_dial's numerals are drawn from the value face's subset (D-106).
        def change(style):
            style["type"]["numeral_font"]["glyphs"] = "0123456789-k"
        self.edit_style(change, "needle_dial")
        self.assert_check_fails(2, "needle_dial: type.numeral_font's glyphs 'k' are not in the value font's subset")

    def test_numeral_steps_out_of_order_fail(self):
        def change(style):
            style["type"]["numeral_font"]["steps_px"] = [18, 24, 32, 40]
        self.edit_style(change, "needle_dial")
        self.assert_check_fails(2, "type numeral_steps must be in descending order")

    def test_a_changed_unit_text_makes_the_tables_stale(self):
        path = os.path.join(self.schema, "gauge_catalogue", "types.json")
        with open(path, encoding="utf-8") as handle:
            types = json.load(handle)
        types["units"]["speed"]["options"]["kph"]["text"] = "kph"
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(types, handle)
        self.assert_check_fails(1, "stale")

    def test_generating_writes_what_the_check_accepts(self):
        def change(style):
            style["kinds"]["gforce"]["geometry"]["dot_r_ratio"] = 0.05
        self.edit_style(change)
        status, output = self.run_generator()
        self.assertEqual(status, 0, output)
        status, output = self.run_generator("--check")
        self.assertEqual(status, 0, output)
        with open(os.path.join(self.schema, "generated", "gauge_styles.ts"), encoding="utf-8") as handle:
            schema_typescript = handle.read()
        with open(self.console_styles, encoding="utf-8") as handle:
            console_typescript = handle.read()
        self.assertIn("dot_r_ratio: 0.05,", schema_typescript)
        self.assertEqual(console_typescript, schema_typescript)

    def test_an_edited_console_copy_is_stale(self):
        with open(self.console_styles, "a", encoding="utf-8") as handle:
            handle.write("// edited by hand\n")
        self.assert_check_fails(1, "stale: gauge_styles_generated.ts")

    def test_the_console_copy_is_the_schema_copy(self):
        with open(os.path.join(support.SCHEMA_DIR, "generated", "gauge_styles.ts"), encoding="utf-8") as handle:
            schema_typescript = handle.read()
        with open(CONSOLE_STYLES, encoding="utf-8") as handle:
            self.assertEqual(handle.read(), schema_typescript)


if __name__ == "__main__":
    unittest.main()
