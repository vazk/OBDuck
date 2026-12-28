"""The GV6 font spike's host tools: which faces measure_fonts.py measures, and the licence lines
it reads.

None of this needs fontTools, lv_font_conv or ESP-IDF.
"""

import os
import sys
import tempfile
import unittest

import support

sys.path.insert(0, os.path.join(support.TOOLS_DIR, "fonts"))

import measure_fonts  # noqa: E402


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


if __name__ == "__main__":
    unittest.main()
