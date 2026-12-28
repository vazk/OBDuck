"""The GV6 font spike's host tools: which faces measure_fonts.py measures, the licence lines it
reads, and read_spike_log.py's parse of the block the spike firmware prints.

None of this needs fontTools, lv_font_conv, ESP-IDF or a board.
"""

import os
import sys
import tempfile
import unittest

import support

sys.path.insert(0, os.path.join(support.TOOLS_DIR, "fonts"))

import measure_fonts  # noqa: E402
import read_spike_log  # noqa: E402

SAMPLE_BLOCK = """\
I (812) font_spike: measuring; the result block follows and repeats every 10000 ms

=== FONT_SPIKE BEGIN 1 ===
meta lvgl=9.6.0 face=nunito_800 ttf_bytes=2996 cpu_mhz=240 lv_pool_bytes=40960 psram_pool_bytes=1048576 ttf_cache_glyphs=16 bitmap_fonts=62 value_faces=19 panel=CO5300 done=1
heap when=boot internal_free=300000 internal_largest=200000 internal_min=290000 psram_free=8000000 psram_min=8000000
heap when=end internal_free=220000 internal_largest=150000 internal_min=210000 psram_free=6900000 psram_min=6900000
glyph font=ttf size=140 glyphs=14 first_total_us=90000 first_max_us=9000 cached_total_us=700 cached_max_us=80 font_bytes=900 cache_bytes=98000 largest_box_px=9000
glyph font=bmp_4bpp_rle size=140 glyphs=14 first_total_us=5000 first_max_us=500 cached_total_us=5000 cached_max_us=500 font_bytes=0 cache_bytes=0 largest_box_px=9000
render font=ttf size=140 text=-0.45 first_us=40000 render_avg_us=3000 render_max_us=3500 frame_avg_us=6000 frame_max_us=7000 w=300 h=170
full font=ttf size=140 text=88.8 render_avg_us=12000 frame_avg_us=30000 frame_max_us=31000
steady font=ttf size=140 frames=300 frame_avg_us=6000 lv_allocs=1200 lv_allocs_psram=600 lv_alloc_bytes=900000 lv_used_delta=0 lv_blocks_delta=0 lv_peak_delta=0 internal_free_delta=0 psram_free_delta=0 internal_min_delta=0
pool lv_total=1089536 lv_used=300000 lv_peak=320000 lv_blocks=90 ttf_cache_bytes_44_84_140=150000
stack main_free_bytes=9000 flush_timeouts=0
=== FONT_SPIKE END ===
"""


class FaceTests(unittest.TestCase):
    def test_nineteen_faces_and_seven_style_defaults(self):
        faces, style_defaults = measure_fonts.read_faces(support.REPO_ROOT)
        self.assertEqual(len(faces), 19)
        self.assertEqual(len(set(faces)), 19)
        self.assertEqual(len(style_defaults), 7)
        self.assertEqual(style_defaults[0], ("rounded_ring", "nunito_800"))
        self.assertEqual(len({font_id for _style, font_id in style_defaults}), 7)

    def test_font_source_maps_a_font_id_to_its_fontsource_file(self):
        with tempfile.TemporaryDirectory() as root:
            files = os.path.join(root, "saira-condensed", "files")
            os.makedirs(files)
            support.write(os.path.join(files, "saira-condensed-latin-700-normal.woff2"), "")
            support.write(os.path.join(root, "saira-condensed", "package.json"),
                          '{"version": "6.0.1", "license": "OFL-1.1"}')
            source = measure_fonts.font_source(root, "saira_condensed_700")
        self.assertEqual(source["package"], "@fontsource/saira-condensed")
        self.assertEqual(source["version"], "6.0.1")
        self.assertTrue(source["woff2"].endswith("saira-condensed-latin-700-normal.woff2"))

    def test_licence_header_reads_reserved_font_names(self):
        cases = (
            ('Copyright 2016 The Saira Project Authors (omnibus.type@gmail.com), with reserved font name "Saira".',
             ["Saira"]),
            ("Copyright (c) 2012, Carrois Type Design, with Reserved Font Name 'Share'", ["Share"]),
            ('Copyright 2018 The Orbitron Project Authors, with Reserved Font Name: "Orbitron"', ["Orbitron"]),
            ("Copyright 2014 The Nunito Project Authors (https://github.com/googlefonts/nunito)", []),
        )
        for first_line, reserved in cases:
            with self.subTest(first_line=first_line), tempfile.TemporaryDirectory() as root:
                path = os.path.join(root, "LICENSE")
                support.write(path, first_line + "\n\nThis Font Software is licensed under the SIL Open Font "
                                                 "License, Version 1.1.\n\"Reserved Font Name\" refers to\n")
                header, found = measure_fonts.licence_header(path)
            self.assertEqual(header, first_line)
            self.assertEqual(found, reserved)


class SpikeLogTests(unittest.TestCase):
    def test_the_last_complete_block_is_read(self):
        older = SAMPLE_BLOCK.replace("first_us=40000", "first_us=1")
        truncated = "=== FONT_SPIKE BEGIN 1 ===\nmeta lvgl=9.6.0 done=0\n"
        parsed = read_spike_log.parse_block(read_spike_log.last_block((older + SAMPLE_BLOCK + truncated).splitlines()))
        self.assertEqual(parsed["render"][0]["first_us"], 40000)
        self.assertEqual(parsed["render"][0]["text"], "-0.45")
        self.assertEqual(parsed["meta"][0]["panel"], "CO5300")
        self.assertEqual(len(parsed["glyph"]), 2)
        self.assertEqual(parsed["heap"][1]["when"], "end")

    def test_a_log_without_a_complete_block_is_refused(self):
        with self.assertRaises(read_spike_log.SpikeLogError):
            read_spike_log.last_block(["=== FONT_SPIKE BEGIN 1 ===", "meta done=1"])

    def test_the_report_states_the_steady_state_verdict(self):
        text = read_spike_log.report(read_spike_log.parse_block(read_spike_log.last_block(SAMPLE_BLOCK.splitlines())))
        self.assertIn("System heap unchanged across every steady run: yes", text)
        self.assertIn("| ttf | 140 | -0.45 | 40.00 |", text)
        moved = SAMPLE_BLOCK.replace("psram_free_delta=0", "psram_free_delta=-64")
        text = read_spike_log.report(read_spike_log.parse_block(read_spike_log.last_block(moved.splitlines())))
        self.assertIn("System heap unchanged across every steady run: NO", text)


if __name__ == "__main__":
    unittest.main()
