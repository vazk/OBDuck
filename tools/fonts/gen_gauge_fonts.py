#!/usr/bin/env python3
"""Generate the Gauge's fonts as C sources, committed so the firmware builds offline (GV7, D-102).

    npm install --prefix tools/gauge_gen && npm install --prefix tools/fonts
    python3 -m pip install -r tools/fonts/requirements.txt
    python3 tools/fonts/gen_gauge_fonts.py            write the fonts and their manifest
    python3 tools/fonts/gen_gauge_fonts.py --check    fail if they are stale

D-102: a palette's value font is a TrueType subset, drawn on the Gauge by LVGL's Tiny TTF. Every
value face the styles name (schema/gauge_styles/index.json's styles, every palette) is cut down to
the value glyphs `0123456789.-+:`, with no hinting, its GPOS pair kerning rewritten as a legacy
'kern' table (the only kerning stb_truetype reads here: it skips GPOS extension lookups), and only
the tables stb_truetype reads. Each subset is a Modified Version under the OFL, so its name table
carries a neutral family name, "OBDuck Value NN" by its ValueFont number, for every face alike: five
faces reserve their name (D-102), and none is presented under it. The copyright, version and licence
records are kept.

The build option that draws compiled bitmaps instead (GV6's 4 bpp raw) keeps its fonts: for each
style in DRAWN_STYLES (rounded_ring), every palette's value face at the style's value steps. The
labels are always bitmaps: Montserrat 500 at the label steps, printable ASCII plus U+00B0, for
labels, units, the overlays and the system screens. The faces are tools/gauge_gen's pinned
@fontsource packages, the same WOFF2 the golden images and the Console use; lv_font_conv is
tools/fonts' pinned 1.5.3, and fontTools is requirements.txt's.

Output, in lib_firmware/components/gauge_render/fonts/:

    obduck_value_ttf_<font_id>.c   one TrueType subset each, as a byte array
    obduck_value_<font_id>_<px>.c  the bitmap option's value fonts, from lv_font_conv
    obduck_label_<font_id>_<px>.c  the label fonts, from lv_font_conv
    gauge_fonts_generated.cpp      the tables src/font_tables.hpp declares
    MANIFEST.json                  what was converted, from what, and each file's SHA-256

--check needs no Node: it fails when the manifest does not list exactly the fonts style.json and
index.json ask for, or when a file differs from its recorded SHA-256 (an edit by hand). When
lv_font_conv, the font packages and fontTools are installed it also converts everything again and
compares the bytes; without them it says so, loudly, and that half is skipped.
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
    """Every value face a palette names, in ValueFont order, and the value glyphs and steps every
    style shares."""
    numbers = value_font_numbers(repo)
    faces, _defaults = measure_fonts.read_faces(repo)
    index = read_json(os.path.join(repo, "schema", "gauge_styles", "index.json"))
    glyphs = None
    steps = []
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
    jobs = []
    for font_id in faces:
        number = numbers["VALUE_FONT_" + font_id.upper()]
        jobs.append(dict(name="obduck_value_ttf_%s" % font_id, font_id=font_id, value_font=number,
                         family=TTF_FAMILY % number))
    jobs.sort(key=lambda job: job["value_font"])
    return jobs, glyphs, sorted(steps, reverse=True)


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
    """replace_gpos_with_kern() on a TTF file in place, for lv_font_conv: the labels by the shaper's
    reading, the bitmap value fonts by the first record (gpos_kern_pairs)."""
    from fontTools.ttLib import TTFont
    font = TTFont(ttf_path)
    if "GPOS" not in font:
        return 0
    count = replace_gpos_with_kern(font, characters, keep_empty=True, every_lookup=every_lookup)
    font.save(ttf_path)
    return count


def truetype_subset(woff2, out_path, glyphs, value_font):
    """One value face as Tiny TTF's subset (see the module docstring). Returns its kerning pairs.

    The face is read from the WOFF2 file and saved with its own head.modified, so the bytes depend
    on the face and on fontTools alone."""
    from fontTools import subset
    options = subset.Options()
    options.hinting = False
    options.layout_features = ["kern"]
    options.notdef_outline = False
    options.recalc_timestamp = False
    options.flavor = None
    font = subset.load_font(woff2, options)
    subsetter = subset.Subsetter(options)
    subsetter.populate(text=glyphs)
    subsetter.subset(font)
    pairs = replace_gpos_with_kern(font, glyphs, keep_empty=False, every_lookup=True)
    if "glyf" not in font:
        raise SystemExit("%s has no TrueType outlines (glyf)" % woff2)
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
    return pairs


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
    w(" * its kerning as a 'kern' table, named \"%s\". A Modified Version under the SIL Open Font" % job["family"])
    w(" * License 1.1, whose copyright and licence records it keeps. MANIFEST.json says from what. */")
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


def registry_cpp(jobs, ttf_jobs, ttf_sizes, glyphs, steps):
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
    ttf_jobs, glyphs, steps = wanted_truetype(repo)
    work = tempfile.mkdtemp()
    try:
        sources = {}
        for job in jobs:
            if job["font_id"] in sources:
                continue
            source = measure_fonts.font_source(fontsource, job["font_id"])
            ttf_name = job["font_id"] + ".ttf"
            measure_fonts.to_ttf(source["woff2"], os.path.join(work, ttf_name))
            characters = "".join(chr(c) for c in range(0x20, 0x7F)) + "°" if job["symbols"] is None else job["symbols"]
            source["kerning_pairs"] = flatten_kerning(os.path.join(work, ttf_name), characters,
                                                      every_lookup=job["value_font"] == 0)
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
                command += ["--symbols", job["symbols"]]
            for item in job["ranges"]:
                command += ["-r", item]
            if not COMPRESSED:
                command.append("--no-compress")
            subprocess.run(command, check=True, capture_output=True, cwd=work)
            shutil.copy(os.path.join(work, job["name"] + ".c"), os.path.join(out_dir, job["name"] + ".c"))
            files.append(dict(file=job["name"] + ".c", font_id=job["font_id"], size_px=job["size"],
                              value_font=job["value_font"], glyphs=job["symbols"], ranges=job["ranges"],
                              kerning_pairs=sources[job["font_id"]]["kerning_pairs"],
                              sha256=sha256(os.path.join(out_dir, job["name"] + ".c"))))
        packages = {}
        for font_id, source in sources.items():
            packages[source["package"]] = source["version"]
        faces = []
        ttf_sizes = {}
        for job in ttf_jobs:
            source = measure_fonts.font_source(fontsource, job["font_id"])
            packages[source["package"]] = source["version"]
            ttf_path = os.path.join(work, job["name"] + ".ttf")
            pairs = truetype_subset(source["woff2"], ttf_path, glyphs, job["value_font"])
            with open(ttf_path, "rb") as handle:
                data = handle.read()
            ttf_sizes[job["name"]] = len(data)
            c_path = os.path.join(out_dir, job["name"] + ".c")
            write_text(c_path, ttf_c_source(job, data, glyphs))
            faces.append(dict(file=job["name"] + ".c", font_id=job["font_id"], value_font=job["value_font"],
                              family=job["family"], ttf_bytes=len(data), kerning_pairs=pairs,
                              ttf_sha256=hashlib.sha256(data).hexdigest(), sha256=sha256(c_path)))
        registry = os.path.join(out_dir, "gauge_fonts_generated.cpp")
        write_text(registry, registry_cpp(jobs, ttf_jobs, ttf_sizes, glyphs, steps))
        import fontTools
        manifest = dict(
            generator=GENERATOR, bpp=BPP, compressed=COMPRESSED, drawn_styles=list(DRAWN_STYLES),
            lv_font_conv=converter_version, fonttools=fontTools.version, packages=dict(sorted(packages.items())),
            registry=dict(file="gauge_fonts_generated.cpp", sha256=sha256(registry)), fonts=files,
            truetype=dict(glyphs=glyphs, steps_px=steps, tables=list(TTF_TABLES),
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
    ttf_jobs, glyphs, steps = wanted_truetype(repo)
    truetype = manifest.get("truetype", {})
    ttf_listed = [(f["file"], f["font_id"], f["value_font"], f["family"]) for f in truetype.get("faces", [])]
    ttf_wanted = [(j["name"] + ".c", j["font_id"], j["value_font"], j["family"]) for j in ttf_jobs]
    if ttf_listed != ttf_wanted:
        problems.append("the manifest's TrueType faces are not every palette's value face in ValueFont order: "
                        "%s, not %s" % ([f[1] for f in ttf_listed], [j[1] for j in ttf_wanted]))
    if truetype.get("glyphs") != glyphs or truetype.get("steps_px") != steps:
        problems.append("the manifest's value glyphs or steps are not style.json's %r at %s" % (glyphs, steps))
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
        has_fonttools = True
    except ImportError:
        has_fonttools = False
    count = len(manifest["fonts"]) + len(truetype["faces"])
    if not os.path.isfile(converter) or not os.path.isdir(fontsource) or not has_fonttools:
        print("gen_gauge_fonts: OK - %d fonts match the manifest and what style.json asks for" % count)
        print("SKIPPED: lv_font_conv, the @fontsource packages or fontTools are not installed, so the fonts were "
              "not converted again and compared, and the subsets' names were not read back. Run 'npm install "
              "--prefix tools/gauge_gen && npm install --prefix tools/fonts' and 'python3 -m pip install -r "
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
