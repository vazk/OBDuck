"""gen_gauge_fonts.py: the committed fonts against style.json and their manifest (GV7), and the
TrueType value subsets as it commits them (D-102). Read back from their C arrays, each subset is
named by its ValueFont number and never by its face's name, carries only the value glyphs and the
tables stb_truetype reads, and keeps the kerning a shaper would apply.

The --check tests and the C-array round trip need nothing installed; reading the subsets needs
fontTools, and those tests skip without it.
"""

import json
import os
import shutil
import sys
import tempfile
import unittest

import support

sys.path.insert(0, os.path.join(support.TOOLS_DIR, "fonts"))

import gen_gauge_fonts  # noqa: E402

FONTS_DIR = os.path.join(support.REPO_ROOT, "lib_firmware", "components", "gauge_render", "fonts")
# D-102: the five faces whose licence reserves their name.
RESERVED_NAMES = ("Russo One", "Russo", "Orbitron", "Audiowide", "Saira", "Share Tech", "Share")


class GaugeFontsCheckTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.mkdtemp()
        schema = os.path.join(self.temp, "schema")
        styles = os.path.join(support.SCHEMA_DIR, "gauge_styles")
        os.makedirs(os.path.join(schema, "gauge_styles", "_system"))
        shutil.copy(os.path.join(support.SCHEMA_DIR, "display.proto"), schema)
        shutil.copy(os.path.join(styles, "_system", "system.json"), os.path.join(schema, "gauge_styles", "_system"))
        # Every style: the TrueType subsets are every palette's face, from index.json.
        shutil.copy(os.path.join(styles, "index.json"), os.path.join(schema, "gauge_styles"))
        with open(os.path.join(styles, "index.json"), encoding="utf-8") as handle:
            style_ids = [entry["style_id"] for entry in json.load(handle)["styles"]]
        for style_id in style_ids:
            os.makedirs(os.path.join(schema, "gauge_styles", style_id))
            shutil.copy(os.path.join(styles, style_id, "style.json"), os.path.join(schema, "gauge_styles", style_id))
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

    def test_a_subset_edited_by_hand_fails(self):
        path = os.path.join(self.fonts, "obduck_value_ttf_russo_one_400.c")
        with open(path, "a", encoding="utf-8") as handle:
            handle.write("/* edited */\n")
        status, output = self.check()
        self.assertEqual(status, 1, output)
        self.assertIn("obduck_value_ttf_russo_one_400.c differs from the SHA-256", output)

    def test_a_palette_face_no_subset_carries_fails(self):
        path = os.path.join(self.temp, "schema", "gauge_styles", "fine_line", "style.json")
        with open(path, encoding="utf-8") as handle:
            style = json.load(handle)
        style["palettes"][1]["font_id"] = "inter_600"
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(style, handle)
        status, output = self.check()
        self.assertEqual(status, 1, output)
        self.assertIn("TrueType faces are not every palette's value face", output)

    def test_a_stray_file_fails(self):
        with open(os.path.join(self.fonts, "extra.c"), "w", encoding="utf-8") as handle:
            handle.write("\n")
        status, output = self.check()
        self.assertEqual(status, 1, output)
        self.assertIn("extra.c is not in the manifest", output)


def manifest():
    with open(os.path.join(FONTS_DIR, "MANIFEST.json"), encoding="utf-8") as handle:
        return json.load(handle)


def load_subset(face):
    from fontTools.ttLib import TTFont
    data = gen_gauge_fonts.c_array_bytes(os.path.join(FONTS_DIR, face["file"]))
    handle = tempfile.NamedTemporaryFile(suffix=".ttf", delete=False)
    try:
        handle.write(data)
        handle.close()
        return TTFont(handle.name, lazy=False), data
    finally:
        os.unlink(handle.name)


class CArrayTests(unittest.TestCase):
    def test_a_c_array_reads_back_as_the_bytes_written(self):
        data = bytes(range(256)) + b"\x00\x01"
        job = dict(name="obduck_value_ttf_test_400", value_font=7, family="OBDuck Value 07")
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "x.c")
            support.write(path, gen_gauge_fonts.ttf_c_source(job, data, "0123456789.-+:"))
            self.assertEqual(gen_gauge_fonts.c_array_bytes(path), data)

    def test_every_value_face_has_a_subset_in_value_font_order(self):
        faces = manifest()["truetype"]["faces"]
        self.assertEqual(len(faces), 19)
        self.assertEqual([face["value_font"] for face in faces], list(range(1, 20)))
        for face in faces:
            self.assertEqual(face["family"], "OBDuck Value %02d" % face["value_font"])
            self.assertTrue(os.path.isfile(os.path.join(FONTS_DIR, face["file"])), face["file"])


class SubsetTests(unittest.TestCase):
    def setUp(self):
        try:
            import fontTools  # noqa: F401
        except ImportError:
            raise unittest.SkipTest("fontTools is not installed (tools/fonts/requirements.txt)")

    def test_no_subset_is_named_by_its_face(self):
        for face in manifest()["truetype"]["faces"]:
            with self.subTest(font_id=face["font_id"]):
                font, data = load_subset(face)
                self.assertEqual(len(data), face["ttf_bytes"])
                names = {record.nameID: record.toUnicode() for record in font["name"].names}
                family = "OBDuck Value %02d" % face["value_font"]
                self.assertEqual(names[1], family)
                self.assertEqual(names[4], family)
                self.assertEqual(names[6], "OBDuckValue%02d" % face["value_font"])
                for name_id in (16, 17, 21, 22):
                    self.assertNotIn(name_id, names)
                for name_id in (1, 3, 4, 6):
                    for reserved in RESERVED_NAMES:
                        self.assertNotIn(reserved.lower(), names[name_id].lower())
                # The OFL's notices stay: the copyright record.
                self.assertIn(0, names)

    def test_a_subset_is_the_value_glyphs_and_what_stb_truetype_reads(self):
        glyphs = manifest()["truetype"]["glyphs"]
        for face in manifest()["truetype"]["faces"]:
            with self.subTest(font_id=face["font_id"]):
                font, _data = load_subset(face)
                self.assertEqual(sorted(chr(c) for c in font.getBestCmap()), sorted(glyphs))
                self.assertLessEqual(set(font.keys()) - {"GlyphOrder"}, set(gen_gauge_fonts.TTF_TABLES))
                self.assertNotIn("fpgm", font)
                self.assertNotIn("GPOS", font)

    def test_the_kerning_is_every_lookups_as_a_shaper_applies_it(self):
        # Inter keeps a zero record for (zero, period) in one kern lookup and its kerning in another.
        # Chromium applies both, so the golden images' 0.85 in inter_300 is 7 px narrower than
        # unkerned; reading only the first record found would drop the pair.
        faces = {face["font_id"]: face for face in manifest()["truetype"]["faces"]}
        for font_id, units in (("inter_300", -52), ("inter_600", -57)):
            font, _data = load_subset(faces[font_id])
            pairs = font["kern"].kernTables[0].kernTable
            self.assertEqual(pairs.get(("zero", "period")), units, font_id)
            self.assertEqual(len(pairs), faces[font_id]["kerning_pairs"])

    def test_the_labels_kerning_is_every_lookups_as_a_shaper_applies_it(self):
        # Montserrat keeps zero records in one kern lookup for pairs another kerns, such as
        # (ampersand, backslash) at -80 units; the first record found would lose 534 such pairs.
        from fontTools.ttLib import TTFont
        import measure_fonts
        fontsource = os.path.join(support.TOOLS_DIR, "gauge_gen", "node_modules", "@fontsource")
        try:
            source = measure_fonts.font_source(fontsource, gen_gauge_fonts.LABEL_FONT_ID)
        except SystemExit:
            self.skipTest("the @fontsource packages are not installed (npm install --prefix tools/gauge_gen)")
        with tempfile.TemporaryDirectory() as root:
            path = os.path.join(root, "label.ttf")
            measure_fonts.to_ttf(source["woff2"], path)
            characters = "".join(chr(c) for c in range(0x20, 0x7F)) + "°"
            shaped = gen_gauge_fonts.gpos_kern_pairs(TTFont(path), characters, every_lookup=True)
        self.assertEqual(shaped.get(("ampersand", "backslash")), -80)
        labels = [entry for entry in manifest()["fonts"] if entry["font_id"] == gen_gauge_fonts.LABEL_FONT_ID]
        self.assertEqual(len(labels), 4)
        for entry in labels:
            self.assertEqual(entry["kerning_pairs"], len(shaped), entry["file"])


if __name__ == "__main__":
    unittest.main()
