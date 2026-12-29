#!/usr/bin/env python3
"""Generate the Gauge's fonts as C sources, committed so the firmware builds offline (GV7, D-102).

    npm install --prefix tools/gauge_gen && npm install --prefix tools/fonts
    python3 -m pip install -r tools/fonts/requirements.txt
    python3 tools/fonts/gen_gauge_fonts.py            write the fonts and their manifest
    python3 tools/fonts/gen_gauge_fonts.py --check    fail if they are stale

D-102: a palette's value font is a TrueType subset, drawn on the Gauge by LVGL's Tiny TTF, at the
value steps and at needle_dial's numeral steps (its numerals are drawn in the value face, D-106).
Every value face the styles name (schema/gauge_styles/index.json's styles, every palette) is cut down to
the value glyphs `0123456789.-+:`, with no hinting, its GPOS pair kerning rewritten as a legacy
'kern' table (the only kerning stb_truetype reads here: it skips GPOS extension lookups), and only
the tables stb_truetype reads. Each subset is a Modified Version under the OFL, so its name table
carries a neutral family name, "OBDuck Value NN" by its ValueFont number, for every face alike: five
faces reserve their name (D-102), and none is presented under it. The copyright, version and licence
records are kept.

The Gauge does no text shaping, so what a shaper would change in the text a value draws is built
into each face here (D-106), with HarfBuzz as the oracle: the golden images' Chromium shapes with it.
A value's sign always comes before a digit, so a face that gives a sign another glyph there (Inter's
raised minus and plus) maps the sign's code point to that glyph. The no-data text, NO_DATA_TEXT, is
shaped whole; a glyph the shaper puts there that no value glyph maps to (Barlow Condensed's and
Manrope's joined dashes, JetBrains Mono's, Inter's plain hyphen once '-' is the raised one) gets a
private-use code point from U+E000, and the face's no-data form, the text the renderer draws in
place of NO_DATA_TEXT, is those code points. Every subset is then checked: drawn unshaped, by its
cmap and its 'kern' table as stb_truetype does, each text a value can show and the no-data form
are the glyphs and advances HarfBuzz gives the whole face for the text they stand for.

The build option that draws compiled bitmaps instead (GV6's 4 bpp raw) keeps its fonts: for each
style in DRAWN_STYLES (rounded_ring), every palette's value face at the style's value steps, with
the same forms as the face's subset. The labels are always bitmaps: Montserrat 500 at the label
steps, printable ASCII plus U+00B0, for labels, units, the overlays and the system screens. The
faces are tools/gauge_gen's pinned @fontsource packages, the same WOFF2 the golden images and the
Console use; lv_font_conv is tools/fonts' pinned 1.5.3, and fontTools and uharfbuzz (HarfBuzz) are
requirements.txt's.

Output, in lib_firmware/components/gauge_render/fonts/:

    obduck_value_ttf_<font_id>.c   one TrueType subset each, as a byte array
    obduck_value_<font_id>_<px>.c  the bitmap option's value fonts, from lv_font_conv
    obduck_label_<font_id>_<px>.c  the label fonts, from lv_font_conv
    gauge_fonts_generated.cpp      the tables src/font_tables.hpp declares
    MANIFEST.json                  what was converted, from what, and each file's SHA-256

--check needs no Node: it fails when the manifest does not list exactly the fonts style.json and
index.json ask for, or when a file differs from its recorded SHA-256 (an edit by hand). When
lv_font_conv, the font packages, fontTools and uharfbuzz are installed it also converts everything
again and compares the bytes; without them it says so, loudly, and that half is skipped.
"""

import argparse
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import measure_fonts  # noqa: E402  (read_faces, font_source, to_ttf)

GENERATOR = "tools/fonts/gen_gauge_fonts.py"
DRAWN_STYLES = ("rounded_ring",)
BPP = 4
COMPRESSED = False
LABEL_FONT_ID = "montserrat_500"
LABEL_RANGES = ("0x20-0x7E", "0xB0")
OUT_DIR = os.path.join(REPO_ROOT, "lib_firmware", "components", "gauge_render", "fonts")

# The TrueType subsets (D-102).
TTF_FAMILY = "OBDuck Value %02d"
TTF_POSTSCRIPT = "OBDuckValue%02d"
# What stb_truetype reads, and nothing else.
TTF_TABLES = ("cmap", "glyf", "head", "hhea", "hmtx", "kern", "loca", "maxp", "name", "OS/2", "post")
# The name records kept as they are: the copyright, the version, and the licence and its URL, the
# notices the OFL asks a Modified Version to carry. Every other record is replaced or dropped.
TTF_KEPT_NAME_IDS = (0, 5, 13, 14)
# The records that name the face, each set to the neutral name.
TTF_NAMING_IDS = (1, 3, 4, 6)
# The bitmap option's value fonts sit in the registry under this preprocessor condition.
BITMAP_CONDITION = "OBDUCK_GAUGE_VALUE_FONTS_BITMAP"

# What a shaper changes in value text (D-106, the module docstring). NO_DATA_TEXT is gauge_render's
# (fonts.hpp) and gen.py's. A sign is always followed by a digit; ':' is never drawn by a value (no
# value format writes one), so its contextual forms are not built in.
NO_DATA_TEXT = "---"
SIGNS = "-+"
DIGITS = "0123456789"
FORM_FIRST_CODEPOINT = 0xE000
# font_tables.hpp's MAX_FORM_GLYPHS and MAX_NO_DATA_LETTERS.
MAX_FORM_GLYPHS = 2
MAX_NO_DATA_LETTERS = len(NO_DATA_TEXT)
# Longer values, besides every pair of neighbours a value can have, checked against the shaper.
CHECKED_VALUES = ("-12.5", "-0.85", "1234567890", "-1234.5", "+0.25")


def read_json(path):
    with io.open(path, encoding="utf-8") as handle:
        return json.load(handle)


def value_font_numbers(repo):
    sys.path.insert(0, os.path.join(REPO_ROOT, "tools"))
    import check_gauge_enums
    enums = check_gauge_enums.proto_enums(os.path.join(repo, "schema", "display.proto"))
    return dict(enums.get("ValueFont", []))


def wanted_fonts(repo):
    """The bitmap fonts: (name, font_id, size, symbols, ranges, value_font) for the bitmap option's
    value faces (DRAWN_STYLES) and for the labels."""
    numbers = value_font_numbers(repo)
    jobs = []
    label_sizes = []
    for style_id in DRAWN_STYLES:
        style = read_json(os.path.join(repo, "schema", "gauge_styles", style_id, "style.json"))
        steps = style["type"]["value_font"]["steps_px"]
        glyphs = style["type"]["value_font"]["glyphs"]
        for palette in style["palettes"]:
            font_id = palette["font_id"]
            for size in steps:
                name = "obduck_value_%s_%d" % (font_id, size)
                if any(j["name"] == name for j in jobs):
                    continue
                jobs.append(dict(name=name, font_id=font_id, size=size, symbols=glyphs, ranges=[],
                                 value_font=numbers["VALUE_FONT_" + font_id.upper()]))
        for key in ("label_font", "unit_font"):
            for size in style["type"][key]["steps_px"]:
                if size not in label_sizes:
                    label_sizes.append(size)
    system = read_json(os.path.join(repo, "schema", "gauge_styles", "_system", "system.json"))
    for size in system["font"]["sizes_px"]:
        if size not in label_sizes:
            label_sizes.append(size)
    for size in sorted(label_sizes, reverse=True):
        jobs.append(dict(name="obduck_label_%s_%d" % (LABEL_FONT_ID, size), font_id=LABEL_FONT_ID, size=size,
                         symbols=None, ranges=list(LABEL_RANGES), value_font=0))
    return jobs


def wanted_truetype(repo):
    """Every value face a palette names, in ValueFont order; the value glyphs and steps every style
    shares; and the sizes a face is drawn at, the value steps and every style's numeral steps."""
    numbers = value_font_numbers(repo)
    faces, _defaults = measure_fonts.read_faces(repo)
    index = read_json(os.path.join(repo, "schema", "gauge_styles", "index.json"))
    glyphs = None
    steps = []
    sizes = []
    for entry in index["styles"]:
        style = read_json(os.path.join(repo, "schema", "gauge_styles", entry["style_id"], "style.json"))
        value_font = style["type"]["value_font"]
        if glyphs is None:
            glyphs = value_font["glyphs"]
        elif value_font["glyphs"] != glyphs:
            raise SystemExit("%s's value glyphs %r differ from %r: one subset serves every style"
                             % (entry["style_id"], value_font["glyphs"], glyphs))
        for size in value_font["steps_px"]:
            if size not in steps:
                steps.append(size)
        numeral_font = style["type"].get("numeral_font")
        if numeral_font is not None and set(numeral_font["glyphs"]) - set(glyphs):
            raise SystemExit("%s's numeral glyphs %r are not all in the value subset %r"
                             % (entry["style_id"], numeral_font["glyphs"], glyphs))
        for size in value_font["steps_px"] + (numeral_font["steps_px"] if numeral_font else []):
            if size not in sizes:
                sizes.append(size)
    jobs = []
    for font_id in faces:
        number = numbers["VALUE_FONT_" + font_id.upper()]
        jobs.append(dict(name="obduck_value_ttf_%s" % font_id, font_id=font_id, value_font=number,
                         family=TTF_FAMILY % number))
    jobs.sort(key=lambda job: job["value_font"])
    return jobs, glyphs, sorted(steps, reverse=True), sorted(sizes, reverse=True)


def gpos_kern_pairs(font, characters, every_lookup):
    """The face's GPOS pair kerning over `characters`, as {(left glyph, right glyph): x advance}.

    lv_font_conv reads kerning through opentype.js, and stb_truetype reads GPOS lookup type 2 only;
    neither finds the pairs a GPOS keeps in extension lookups (Montserrat's). The pairs are read here
    with fontTools.

    every_lookup=True reads them as a shaper (HarfBuzz, and so the golden images' Chromium) applies
    them: in each of the kern feature's lookups the first subtable that covers the pair (a class
    pair table covers every right glyph, its class 0 included), and the lookups' values summed.
    Inter keeps a zero record for (zero, period) in one lookup and its -52 units in another, so
    both matter; so does Montserrat, whose labels would lose 534 pairs. False is the reading the
    bitmap value fonts were converted with, kept so the bitmap option's bytes do not move: the first
    record for a pair in any lookup wins, a zero one too, which loses such pairs."""
    cmap = font.getBestCmap()
    glyphs = sorted({cmap[ord(ch)] for ch in characters if ord(ch) in cmap})
    wanted = set(glyphs)
    gpos = font["GPOS"].table
    lookups = []
    for record in gpos.FeatureList.FeatureRecord:
        if record.FeatureTag == "kern":
            for index in record.Feature.LookupListIndex:
                if index not in lookups:
                    lookups.append(index)
    pairs = {}
    for index in sorted(lookups):
        lookup = gpos.LookupList.Lookup[index]
        applied = set()
        for subtable in lookup.SubTable:
            kind = lookup.LookupType
            if kind == 9:
                kind = subtable.ExtensionLookupType
                subtable = subtable.ExtSubTable
            if kind != 2:
                continue
            found = {}
            covered = subtable.Coverage.glyphs
            if subtable.Format == 1:
                for i, first in enumerate(covered):
                    if first not in wanted:
                        continue
                    for record in subtable.PairSet[i].PairValueRecord:
                        if record.SecondGlyph in wanted:
                            found[(first, record.SecondGlyph)] = (
                                getattr(record.Value1, "XAdvance", 0) if record.Value1 else 0) or 0
            elif subtable.Format == 2:
                classes1 = subtable.ClassDef1.classDefs
                classes2 = subtable.ClassDef2.classDefs
                for first in covered:
                    if first not in wanted:
                        continue
                    row = subtable.Class1Record[classes1.get(first, 0)].Class2Record
                    for second in glyphs:
                        record = row[classes2.get(second, 0)]
                        found[(first, second)] = (getattr(record.Value1, "XAdvance", 0) if record.Value1 else 0) or 0
            for pair, value in found.items():
                if every_lookup:
                    if pair not in applied:
                        applied.add(pair)
                        pairs[pair] = pairs.get(pair, 0) + value
                elif pair not in pairs:
                    pairs[pair] = value
    return {pair: value for pair, value in sorted(pairs.items()) if value}


def replace_gpos_with_kern(font, characters, keep_empty, every_lookup):
    """Writes the face's GPOS pair kerning over `characters` (gpos_kern_pairs) as a legacy 'kern'
    table and drops GPOS, so a reader of 'kern' sees exactly these pairs. Returns the number of
    pairs."""
    from fontTools.ttLib import newTable
    from fontTools.ttLib.tables._k_e_r_n import KernTable_format_0
    if "GPOS" not in font:
        return 0
    pairs = gpos_kern_pairs(font, characters, every_lookup)
    del font["GPOS"]
    if not pairs and not keep_empty:
        return 0
    table = KernTable_format_0()
    table.version = 0
    table.coverage = 1
    table.format = 0
    table.tupleIndex = None
    table.kernTable = pairs
    kern = newTable("kern")
    kern.version = 0
    kern.kernTables = [table]
    font["kern"] = kern
    return len(pairs)


def flatten_kerning(ttf_path, characters, every_lookup):
    """replace_gpos_with_kern() on a TTF file in place, for lv_font_conv: the labels, by the
    shaper's reading (gpos_kern_pairs). The bitmap value fonts are bitmap_value_face's."""
    from fontTools.ttLib import TTFont
    font = TTFont(ttf_path)
    if "GPOS" not in font:
        return 0
    count = replace_gpos_with_kern(font, characters, keep_empty=True, every_lookup=every_lookup)
    font.save(ttf_path)
    return count


def bitmap_value_face(ttf_path, glyphs):
    """A whole value face, in place, as lv_font_conv converts it for the bitmap option: its forms
    in its cmap, the same as its subset's (value_forms), and its kerning flattened by the first
    record (flatten_kerning). Returns its kerning pairs and its forms."""
    from fontTools.ttLib import TTFont
    with open(ttf_path, "rb") as handle:
        data = handle.read()
    font = TTFont(io.BytesIO(data))
    forms = value_forms(data, font, glyphs)
    apply_forms(font, forms)
    pairs = 0
    if "GPOS" in font:
        pairs = replace_gpos_with_kern(font, drawn_characters(glyphs, forms), keep_empty=True, every_lookup=False)
    font.save(ttf_path)
    return pairs, forms


def face_bytes(woff2):
    """The face as the TrueType bytes HarfBuzz reads (it reads no WOFF2): its tables as published."""
    from fontTools.ttLib import TTFont
    font = TTFont(woff2)
    font.flavor = None
    out = io.BytesIO()
    font.save(out)
    return out.getvalue()


class Shaper:
    """HarfBuzz over one whole face, with its default features, as Chromium shapes the golden
    images' SVG text: a text's glyphs, by name in `order` (the face's glyph order as fontTools reads
    it), and their positions in font units."""

    def __init__(self, data, order):
        import uharfbuzz
        self.hb = uharfbuzz
        self.font = uharfbuzz.Font(uharfbuzz.Face(data))
        self.order = order

    def shape(self, text):
        buf = self.hb.Buffer()
        buf.add_str(text)
        buf.guess_segment_properties()
        self.hb.shape(self.font, buf, {})
        return [dict(glyph=self.order[info.codepoint], advance=pos.x_advance, dx=pos.x_offset, dy=pos.y_offset)
                for info, pos in zip(buf.glyph_infos, buf.glyph_positions)]


def value_forms(data, font, glyphs):
    """What a shaper changes in the text a value draws, in the whole face `data` (TTF bytes) that
    `font` (fontTools) reads (the module docstring): {"signs": {sign: glyph a digit after it makes
    it}, only where that is not its cmap glyph; "extra": [[code point, glyph]] for the glyphs the
    no-data text needs that no value glyph maps to; "no_data": the no-data form}."""
    shaper = Shaper(data, font.getGlyphOrder())
    cmap = font.getBestCmap()
    signs = {}
    for sign in SIGNS:
        if sign not in glyphs:
            continue
        found = sorted({shaper.shape(sign + digit)[0]["glyph"] for digit in DIGITS})
        if len(found) != 1:
            raise SystemExit("%r before a digit is %s, not one glyph: one cmap entry cannot draw it" % (sign, found))
        if found[0] != cmap[ord(sign)]:
            signs[sign] = found[0]
    drawn = {}
    for ch in glyphs:
        drawn.setdefault(signs.get(ch, cmap[ord(ch)]), ch)
    extra = []
    no_data = ""
    for glyph in (item["glyph"] for item in shaper.shape(NO_DATA_TEXT)):
        if glyph not in drawn:
            drawn[glyph] = chr(FORM_FIRST_CODEPOINT + len(extra))
            extra.append([FORM_FIRST_CODEPOINT + len(extra), glyph])
        no_data += drawn[glyph]
    if len(extra) > MAX_FORM_GLYPHS or len(no_data) > MAX_NO_DATA_LETTERS:
        raise SystemExit("the no-data form %r needs %d glyphs beyond the value glyphs, more than font_tables.hpp's %d"
                         % (no_data, len(extra), MAX_FORM_GLYPHS))
    return dict(signs=signs, extra=extra, no_data=no_data)


def apply_forms(font, forms):
    """Maps each sign to its form and each extra glyph to its private-use code point, in every
    Unicode cmap subtable of `font`, which must hold those glyphs."""
    for table in font["cmap"].tables:
        if not table.isUnicode():
            continue
        for sign, glyph in forms["signs"].items():
            table.cmap[ord(sign)] = glyph
        for codepoint, glyph in forms["extra"]:
            table.cmap[codepoint] = glyph
    if "OS/2" in font:
        font["OS/2"].updateFirstAndLastCharIndex(font)


def drawn_characters(glyphs, forms):
    """The characters a value font is drawn with: the value glyphs and the no-data form's extras."""
    return glyphs + "".join(chr(codepoint) for codepoint, _glyph in forms["extra"])


def glyph_key(font, name):
    """What makes a glyph the same in two fonts: its advance and side bearing and its outline."""
    glyf = font["glyf"]
    coordinates, ends, flags = glyf[name].getCoordinates(glyf)
    return font["hmtx"][name], tuple(coordinates), tuple(ends), tuple(flags)


def unshaped(font, text):
    """`text` as stb_truetype lays it out in `font`: each letter's cmap glyph, and its advance plus
    the 'kern' table's pair with the next."""
    cmap = font.getBestCmap()
    kern = font["kern"].kernTables[0].kernTable if "kern" in font else {}
    names = [cmap.get(ord(ch)) for ch in text]
    out = []
    for i, name in enumerate(names):
        if name is None:
            out.append(dict(glyph=None, advance=0))
            continue
        following = names[i + 1] if i + 1 < len(names) else None
        out.append(dict(glyph=name, advance=font["hmtx"][name][0] + kern.get((name, following), 0)))
    return out


def checked_texts(glyphs, forms):
    """(what a value means, what the Gauge draws for it): every neighbour a value's letters can
    have (a sign then a digit, two digits, a digit and the point either way), a few whole values,
    and the no-data text and its form."""
    signs = [sign for sign in SIGNS if sign in glyphs]
    texts = [sign + digit for sign in signs for digit in DIGITS]
    texts += [a + b for a in DIGITS for b in DIGITS]
    texts += [digit + "." for digit in DIGITS] + ["." + digit for digit in DIGITS]
    texts += [text for text in CHECKED_VALUES if all(ch in glyphs for ch in text)]
    return [(text, text) for text in texts] + [(NO_DATA_TEXT, forms["no_data"])]


def shaping_problems(subset, face, shaper, glyphs, forms):
    """Where `subset`, drawn unshaped, differs from what `shaper` draws with the whole `face` for
    the same text (checked_texts): a glyph, an advance, or an offset a 'kern' table cannot carry."""
    problems = []
    for meant, drawn in checked_texts(glyphs, forms):
        shaped = shaper.shape(meant)
        plain = unshaped(subset, drawn)
        if len(shaped) != len(plain):
            problems.append("%r: the shaper draws %d glyphs, the subset %d" % (meant, len(shaped), len(plain)))
            continue
        for i, (want, got) in enumerate(zip(shaped, plain)):
            if want["dx"] or want["dy"]:
                problems.append("%r: the shaper offsets glyph %d by (%d, %d)" % (meant, i, want["dx"], want["dy"]))
            elif got["glyph"] is None or glyph_key(face, want["glyph"]) != glyph_key(subset, got["glyph"]):
                problems.append("%r: glyph %d is %s, not the shaper's %s" % (meant, i, got["glyph"], want["glyph"]))
            elif want["advance"] != got["advance"]:
                problems.append("%r: glyph %d advances %d, not the shaper's %d" % (meant, i, got["advance"],
                                                                                 want["advance"]))
    return problems


def truetype_subset(woff2, out_path, glyphs, value_font):
    """One value face as Tiny TTF's subset (see the module docstring), with its forms built in.
    Returns its kerning pairs and its forms (value_forms).

    The face is read from the WOFF2 file and saved with its own head.modified, so the bytes depend
    on the face, fontTools and HarfBuzz alone."""
    from fontTools import subset
    from fontTools.ttLib import TTFont
    data = face_bytes(woff2)
    face = TTFont(io.BytesIO(data))
    forms = value_forms(data, face, glyphs)
    options = subset.Options()
    options.hinting = False
    options.layout_features = ["kern"]
    options.notdef_outline = False
    options.recalc_timestamp = False
    options.flavor = None
    font = subset.load_font(woff2, options)
    subsetter = subset.Subsetter(options)
    subsetter.populate(text=glyphs, glyphs=list(forms["signs"].values()) + [glyph for _cp, glyph in forms["extra"]])
    subsetter.subset(font)
    apply_forms(font, forms)
    pairs = replace_gpos_with_kern(font, drawn_characters(glyphs, forms), keep_empty=False, every_lookup=True)
    if "glyf" not in font:
        raise SystemExit("%s has no TrueType outlines (glyf)" % woff2)
    problems = shaping_problems(font, face, Shaper(data, face.getGlyphOrder()), glyphs, forms)
    if problems:
        raise SystemExit("%s drawn unshaped is not what HarfBuzz draws:\n    %s" % (woff2, "\n    ".join(problems)))
    for tag in list(font.keys()):
        if tag != "GlyphOrder" and tag not in TTF_TABLES:
            del font[tag]
    name = font["name"]
    name.names = [record for record in name.names if record.nameID in TTF_KEPT_NAME_IDS]
    family = TTF_FAMILY % value_font
    postscript = TTF_POSTSCRIPT % value_font
    for name_id, text in ((1, family), (2, "Regular"), (3, postscript), (4, family), (6, postscript)):
        name.setName(text, name_id, 3, 1, 0x409)
    subset.save_font(font, out_path, options)
    return pairs, forms


def naming_records(ttf_path):
    """{nameID: text} of the records that name a face (TTF_NAMING_IDS), and any typographic or
    WWS family record (16, 17, 21, 22), for the reserved-name check."""
    from fontTools.ttLib import TTFont
    font = TTFont(ttf_path)
    return {record.nameID: record.toUnicode() for record in font["name"].names
            if record.nameID in TTF_NAMING_IDS + (16, 17, 21, 22)}


def ttf_c_source(job, data, glyphs):
    o = []
    w = o.append
    w("/* Generated by %s. Do not edit." % GENERATOR)
    w(" *")
    w(" * ValueFont %d as a TrueType subset for LVGL's Tiny TTF (D-102): the glyphs %s only, no hinting," % (
        job["value_font"], glyphs))
    w(" * its kerning as a 'kern' table, its shaped forms in its cmap (D-106), named \"%s\". A" % job["family"])
    w(" * Modified Version under the SIL Open Font License 1.1, whose copyright and licence records it")
    w(" * keeps. MANIFEST.json says from what. */")
    w("")
    w("#include <stdint.h>")
    w("")
    w("const uint8_t %s[%d] = {" % (job["name"], len(data)))
    for start in range(0, len(data), 16):
        w("    " + " ".join("0x%02x," % b for b in data[start:start + 16]))
    w("};")
    return "\n".join(o) + "\n"


def sha256(path):
    with open(path, "rb") as handle:
        return hashlib.sha256(handle.read()).hexdigest()


def c_string(text):
    """`text` as a C string literal of UTF-8: a code point past ASCII as its bytes in hex, in a
    literal of its own so no hex escape runs into the letter after it."""
    parts = []
    for ch in text:
        if ord(ch) < 0x80:
            if parts and not parts[-1].startswith("\\x"):
                parts[-1] += ch
            else:
                parts.append(ch)
        else:
            parts.append("".join("\\x%02x" % b for b in ch.encode("utf-8")))
    return " ".join('"%s"' % part for part in parts) if parts else '""'


def registry_cpp(jobs, ttf_jobs, ttf_sizes, glyphs, steps, forms, sizes):
    values = [j for j in jobs if j["value_font"]]
    labels = [j for j in jobs if not j["value_font"]]
    o = []
    w = o.append
    w("// Generated by %s. Do not edit." % GENERATOR)
    w("// The tables src/font_tables.hpp declares (MANIFEST.json says from what): the value faces as")
    w("// TrueType subsets, or under %s the value bitmaps; and the label bitmaps." % BITMAP_CONDITION)
    w("")
    w('#include "font_tables.hpp"')
    w("")
    w('extern "C" {')
    w("#if %s" % BITMAP_CONDITION)
    for job in values:
        w("extern const lv_font_t %s;" % job["name"])
    w("#else")
    for job in ttf_jobs:
        w("extern const uint8_t %s[];" % job["name"])
    w("#endif")
    for job in labels:
        w("extern const lv_font_t %s;" % job["name"])
    w("}")
    w("")
    w("namespace obduck {")
    w("namespace gauge_render {")
    w("namespace font_tables {")
    w("")
    w('const char VALUE_GLYPHS[] = "%s";' % glyphs)
    w("const uint16_t VALUE_STEPS_PX[] = {%s};" % ", ".join(str(s) for s in steps))
    w("const std::size_t VALUE_STEP_COUNT = %d;" % len(steps))
    w("static_assert(%d <= MAX_VALUE_STEPS, \"more value steps than the font table holds\");" % len(steps))
    w("const uint16_t TRUETYPE_SIZES_PX[] = {%s};" % ", ".join(str(s) for s in sizes))
    w("const std::size_t TRUETYPE_SIZE_COUNT = %d;" % len(sizes))
    w("static_assert(%d <= MAX_TRUETYPE_SIZES, \"more TrueType sizes than the font table holds\");" % len(sizes))
    w("")
    w("#if %s" % BITMAP_CONDITION)
    w("const BitmapFont VALUE_BITMAPS[] = {")
    for job in values:
        w("    {%d, %d, &%s}," % (job["value_font"], job["size"], job["name"]))
    w("};")
    w("const std::size_t VALUE_BITMAP_COUNT = %d;" % len(values))
    w("#else")
    w("const TrueTypeFace VALUE_FACES[] = {")
    for job in ttf_jobs:
        w("    {%d, %s, %d}," % (job["value_font"], job["name"], ttf_sizes[job["name"]]))
    w("};")
    w("const std::size_t VALUE_FACE_COUNT = %d;" % len(ttf_jobs))
    w("static_assert(%d <= MAX_VALUE_FACES, \"more value faces than the font table holds\");" % len(ttf_jobs))
    w("#endif")
    w("")
    w("// Each face's no-data form (D-106), in either option: \"%s\" as HarfBuzz shapes it in the face." % NO_DATA_TEXT)
    w("const ValueForms VALUE_FORMS[] = {")
    for job in ttf_jobs:
        text = forms[job["font_id"]]["no_data"]
        letters = ", ".join("0x%04X" % ord(ch) for ch in text)
        w("    {%d, %s, {%s, 0}}," % (job["value_font"], c_string(text), letters))
    w("};")
    w("const std::size_t VALUE_FORM_COUNT = %d;" % len(ttf_jobs))
    w("static_assert(%d <= MAX_FORM_GLYPHS, \"a no-data form adds more glyphs than the font table holds\");" %
      max(len(forms[job["font_id"]]["extra"]) for job in ttf_jobs))
    w("")
    w("const BitmapFont LABEL_FONTS[] = {")
    for job in labels:
        w("    {0, %d, &%s}," % (job["size"], job["name"]))
    w("};")
    w("const std::size_t LABEL_FONT_COUNT = %d;" % len(labels))
    w("")
    w("}  // namespace font_tables")
    w("}  // namespace gauge_render")
    w("}  // namespace obduck")
    return "\n".join(o) + "\n"


def write_text(path, text):
    with io.open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)


def convert(repo, jobs, out_dir, fontsource, converter):
    """Writes every font and the registry into out_dir; returns the manifest."""
    converter_package = os.path.join(os.path.dirname(os.path.realpath(converter)), "package.json")
    converter_version = read_json(converter_package)["version"]
    ttf_jobs, glyphs, steps, sizes = wanted_truetype(repo)
    work = tempfile.mkdtemp()
    try:
        sources = {}
        for job in jobs:
            if job["font_id"] in sources:
                continue
            source = measure_fonts.font_source(fontsource, job["font_id"])
            ttf_name = job["font_id"] + ".ttf"
            measure_fonts.to_ttf(source["woff2"], os.path.join(work, ttf_name))
            if job["symbols"] is None:
                characters = "".join(chr(c) for c in range(0x20, 0x7F)) + "°"
                source["kerning_pairs"] = flatten_kerning(os.path.join(work, ttf_name), characters, every_lookup=True)
                source["forms"] = None
            else:
                source["kerning_pairs"], source["forms"] = bitmap_value_face(os.path.join(work, ttf_name), job["symbols"])
            source["ttf_name"] = ttf_name
            sources[job["font_id"]] = source
        os.makedirs(out_dir, exist_ok=True)
        files = []
        for job in jobs:
            # Relative paths from the scratch directory, so the Opts line lv_font_conv writes into
            # each file is the same on every machine.
            command = [os.path.abspath(converter), "--font", sources[job["font_id"]]["ttf_name"], "--size", str(job["size"]),
                       "--bpp", str(BPP), "--format", "lvgl", "--lv-include", "lvgl.h", "--lv-font-name", job["name"],
                       "-o", job["name"] + ".c"]
            if job["symbols"] is not None:
                command += ["--symbols", drawn_characters(job["symbols"], sources[job["font_id"]]["forms"])]
            for item in job["ranges"]:
                command += ["-r", item]
            if not COMPRESSED:
                command.append("--no-compress")
            subprocess.run(command, check=True, capture_output=True, cwd=work)
            shutil.copy(os.path.join(work, job["name"] + ".c"), os.path.join(out_dir, job["name"] + ".c"))
            files.append(dict(file=job["name"] + ".c", font_id=job["font_id"], size_px=job["size"],
                              value_font=job["value_font"], glyphs=job["symbols"], ranges=job["ranges"],
                              kerning_pairs=sources[job["font_id"]]["kerning_pairs"],
                              forms=sources[job["font_id"]]["forms"],
                              sha256=sha256(os.path.join(out_dir, job["name"] + ".c"))))
        packages = {}
        for font_id, source in sources.items():
            packages[source["package"]] = source["version"]
        faces = []
        ttf_sizes = {}
        forms = {}
        for job in ttf_jobs:
            source = measure_fonts.font_source(fontsource, job["font_id"])
            packages[source["package"]] = source["version"]
            ttf_path = os.path.join(work, job["name"] + ".ttf")
            pairs, face_forms = truetype_subset(source["woff2"], ttf_path, glyphs, job["value_font"])
            if sources.get(job["font_id"], {}).get("forms") not in (None, face_forms):
                raise SystemExit("%s's bitmap forms differ from its subset's" % job["font_id"])
            forms[job["font_id"]] = face_forms
            with open(ttf_path, "rb") as handle:
                data = handle.read()
            ttf_sizes[job["name"]] = len(data)
            c_path = os.path.join(out_dir, job["name"] + ".c")
            write_text(c_path, ttf_c_source(job, data, glyphs))
            faces.append(dict(file=job["name"] + ".c", font_id=job["font_id"], value_font=job["value_font"],
                              family=job["family"], ttf_bytes=len(data), kerning_pairs=pairs, forms=face_forms,
                              ttf_sha256=hashlib.sha256(data).hexdigest(), sha256=sha256(c_path)))
        registry = os.path.join(out_dir, "gauge_fonts_generated.cpp")
        write_text(registry, registry_cpp(jobs, ttf_jobs, ttf_sizes, glyphs, steps, forms, sizes))
        import fontTools
        import uharfbuzz
        manifest = dict(
            generator=GENERATOR, bpp=BPP, compressed=COMPRESSED, drawn_styles=list(DRAWN_STYLES),
            lv_font_conv=converter_version, fonttools=fontTools.version, uharfbuzz=uharfbuzz.__version__,
            harfbuzz=uharfbuzz.version_string(), packages=dict(sorted(packages.items())),
            registry=dict(file="gauge_fonts_generated.cpp", sha256=sha256(registry)), fonts=files,
            truetype=dict(glyphs=glyphs, steps_px=steps, sizes_px=sizes, tables=list(TTF_TABLES),
                          ttf_bytes=sum(face["ttf_bytes"] for face in faces), faces=faces),
            licence="Every face is under the SIL Open Font License 1.1; each converted font and each subset is a "
                    "Modified Version, and no subset carries its face's name (D-102). The licence texts are in the "
                    "@fontsource packages (rollout/execution/gv6-font-spike.md, section 2).")
        write_text(os.path.join(out_dir, "MANIFEST.json"), json.dumps(manifest, indent=1, ensure_ascii=False) + "\n")
        return manifest
    finally:
        shutil.rmtree(work)


def reserved_name_problems(out_dir, manifest, fontsource):
    """A subset whose naming records carry its face's Reserved Font Name, or anything but the
    neutral name (D-102). Reads the subsets back from their C arrays."""
    problems = []
    work = tempfile.mkdtemp()
    try:
        for face in manifest["truetype"]["faces"]:
            data = c_array_bytes(os.path.join(out_dir, face["file"]))
            path = os.path.join(work, face["font_id"] + ".ttf")
            with open(path, "wb") as handle:
                handle.write(data)
            records = naming_records(path)
            family = TTF_FAMILY % face["value_font"]
            postscript = TTF_POSTSCRIPT % face["value_font"]
            wanted = {1: family, 3: postscript, 4: family, 6: postscript}
            if records != wanted:
                problems.append("%s names its face %r, not %r" % (face["file"], records, wanted))
            source = measure_fonts.font_source(fontsource, face["font_id"])
            _header, reserved = measure_fonts.licence_header(source["license_file"])
            for name in reserved:
                for text in records.values():
                    if name.lower() in text.lower():
                        problems.append("%s carries the Reserved Font Name %r" % (face["file"], name))
    finally:
        shutil.rmtree(work)
    return problems


def c_array_bytes(path):
    """The bytes of a generated TrueType C array."""
    data = bytearray()
    with io.open(path, encoding="utf-8") as handle:
        inside = False
        for line in handle:
            if line.startswith("const uint8_t "):
                inside = True
                continue
            if inside:
                if line.startswith("};"):
                    break
                data.extend(int(item, 16) for item in line.replace(",", " ").split())
    return bytes(data)


def check(repo, out_dir, fontsource, converter):
    problems = []
    manifest_path = os.path.join(out_dir, "MANIFEST.json")
    if not os.path.isfile(manifest_path):
        print("gen_gauge_fonts: FAIL - %s is missing" % os.path.relpath(manifest_path, repo))
        return 1
    manifest = read_json(manifest_path)
    jobs = wanted_fonts(repo)
    listed = [(f["file"], f["size_px"], f["value_font"], f["glyphs"], f["ranges"]) for f in manifest["fonts"]]
    wanted = [(j["name"] + ".c", j["size"], j["value_font"], j["symbols"], j["ranges"]) for j in jobs]
    for item in wanted:
        if item not in listed:
            problems.append("style.json asks for %s at %d px, which the manifest does not list" % (item[0], item[1]))
    for item in listed:
        if item not in wanted:
            problems.append("the manifest lists %s, which no drawn style asks for" % item[0])
    if manifest.get("bpp") != BPP or manifest.get("compressed") != COMPRESSED:
        problems.append("the manifest's bpp or compression is not %d bpp %s" % (BPP, "RLE" if COMPRESSED else "raw"))
    ttf_jobs, glyphs, steps, sizes = wanted_truetype(repo)
    truetype = manifest.get("truetype", {})
    ttf_listed = [(f["file"], f["font_id"], f["value_font"], f["family"]) for f in truetype.get("faces", [])]
    ttf_wanted = [(j["name"] + ".c", j["font_id"], j["value_font"], j["family"]) for j in ttf_jobs]
    if ttf_listed != ttf_wanted:
        problems.append("the manifest's TrueType faces are not every palette's value face in ValueFont order: "
                        "%s, not %s" % ([f[1] for f in ttf_listed], [j[1] for j in ttf_wanted]))
    if truetype.get("glyphs") != glyphs or truetype.get("steps_px") != steps:
        problems.append("the manifest's value glyphs or steps are not style.json's %r at %s" % (glyphs, steps))
    if truetype.get("sizes_px") != sizes:
        problems.append("the manifest's TrueType sizes %s are not style.json's value and numeral steps %s"
                        % (truetype.get("sizes_px"), sizes))
    for entry in manifest["fonts"] + truetype.get("faces", []) + [manifest["registry"]]:
        path = os.path.join(out_dir, entry["file"])
        if not os.path.isfile(path):
            problems.append("%s is missing" % entry["file"])
        elif sha256(path) != entry["sha256"]:
            problems.append("%s differs from the SHA-256 the manifest records: it was edited by hand" % entry["file"])
    expected_files = ({f["file"] for f in manifest["fonts"]} | {f["file"] for f in truetype.get("faces", [])} |
                      {"gauge_fonts_generated.cpp", "MANIFEST.json"})
    for name in os.listdir(out_dir):
        if name not in expected_files:
            problems.append("%s is not in the manifest" % name)
    if problems:
        for problem in problems:
            print("gen_gauge_fonts: FAIL - %s" % problem)
        print("gen_gauge_fonts: run 'python3 %s'" % GENERATOR)
        return 1
    try:
        import fontTools  # noqa: F401  (the conversion reads kerning and writes the subsets with it)
        import uharfbuzz  # noqa: F401  (and shapes each face for its forms, D-106)
        has_python_packages = True
    except ImportError:
        has_python_packages = False
    count = len(manifest["fonts"]) + len(truetype["faces"])
    if not os.path.isfile(converter) or not os.path.isdir(fontsource) or not has_python_packages:
        print("gen_gauge_fonts: OK - %d fonts match the manifest and what style.json asks for" % count)
        print("SKIPPED: lv_font_conv, the @fontsource packages, fontTools or uharfbuzz are not installed, so the "
              "fonts were not converted again and compared, and the subsets' names were not read back. Run 'npm "
              "install --prefix tools/gauge_gen && npm install --prefix tools/fonts' and 'python3 -m pip install -r "
              "tools/fonts/requirements.txt'. Under ESP-IDF's export.sh, python3 is ESP-IDF's own, which has no "
              "fontTools.")
        return 0
    names = reserved_name_problems(out_dir, manifest, fontsource)
    if names:
        for problem in names:
            print("gen_gauge_fonts: FAIL - %s" % problem)
        return 1
    scratch = tempfile.mkdtemp()
    try:
        convert(repo, jobs, scratch, fontsource, converter)
        stale = []
        for name in sorted(os.listdir(scratch)):
            with open(os.path.join(scratch, name), "rb") as a:
                fresh = a.read()
            path = os.path.join(out_dir, name)
            current = open(path, "rb").read() if os.path.isfile(path) else None
            if fresh != current:
                stale.append(name)
        if stale:
            print("gen_gauge_fonts: FAIL - stale: %s. Run 'python3 %s'." % (", ".join(stale), GENERATOR))
            return 1
    finally:
        shutil.rmtree(scratch)
    print("gen_gauge_fonts: OK - %d fonts converted again and identical; no subset carries its face's name" % count)
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--repo", default=REPO_ROOT)
    parser.add_argument("--out-dir", default=None)
    parser.add_argument("--fontsource", default=None)
    parser.add_argument("--converter", default=None)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args(argv)
    repo = os.path.abspath(args.repo)
    out_dir = args.out_dir or os.path.join(repo, "lib_firmware", "components", "gauge_render", "fonts")
    fontsource = args.fontsource or os.path.join(REPO_ROOT, "tools", "gauge_gen", "node_modules", "@fontsource")
    converter = args.converter or os.path.join(REPO_ROOT, "tools", "fonts", "node_modules", ".bin", "lv_font_conv")
    if args.check:
        return check(repo, out_dir, fontsource, converter)
    if not os.path.isfile(converter):
        raise SystemExit("lv_font_conv is missing. Run `npm install --prefix tools/fonts`.")
    jobs = wanted_fonts(repo)
    if os.path.isdir(out_dir):
        for name in os.listdir(out_dir):
            os.remove(os.path.join(out_dir, name))
    manifest = convert(repo, jobs, out_dir, fontsource, converter)
    names = reserved_name_problems(out_dir, manifest, fontsource)
    if names:
        raise SystemExit("\n".join(names))
    total = sum(os.path.getsize(os.path.join(out_dir, f["file"])) for f in manifest["fonts"])
    print("gen_gauge_fonts: wrote %d bitmap fonts (%d bytes of C) and %d TrueType subsets (%d bytes) to %s" % (
        len(manifest["fonts"]), total, len(manifest["truetype"]["faces"]), manifest["truetype"]["ttf_bytes"],
        os.path.relpath(out_dir, repo)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
