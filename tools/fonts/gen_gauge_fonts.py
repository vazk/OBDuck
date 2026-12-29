#!/usr/bin/env python3
"""Generate the Gauge's bitmap fonts as LVGL C sources, committed so the firmware builds offline (GV7).

    npm install --prefix tools/gauge_gen && npm install --prefix tools/fonts
    python3 -m pip install -r tools/fonts/requirements.txt
    python3 tools/fonts/gen_gauge_fonts.py            write the fonts and their manifest
    python3 tools/fonts/gen_gauge_fonts.py --check    fail if they are stale

GV6's board run: bitmaps, option A, 4 bpp raw. RLE took 22.6 ms to draw a 140 px value, over
the 20 ms frame (rollout/execution/gv6-font-spike.md). For each drawn style (DRAWN_STYLES, rounded_ring until
GV9), every palette's value face at the style's value steps, with the style's value glyphs; and
Montserrat 500 at the label steps, printable ASCII plus U+00B0, for labels, units, the overlays and
the system screens. The faces are tools/gauge_gen's pinned @fontsource packages, the same WOFF2 the
golden images and the Console use; lv_font_conv is tools/fonts' pinned 1.5.3.

Output, in lib_firmware/components/gauge_render/fonts/:

    <name>.c                       one LVGL font each, from lv_font_conv
    gauge_fonts_generated.cpp      the registry: ValueFont and size -> lv_font_t
    MANIFEST.json                  what was converted, from what, and each file's SHA-256

--check needs no Node: it fails when the manifest does not list exactly the fonts style.json asks
for, or when a file differs from its recorded SHA-256 (an edit by hand). When lv_font_conv and the
font packages are installed it also converts everything again and compares the bytes; without them
it says so, loudly, and that half is skipped.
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

import measure_fonts  # noqa: E402  (font_source, to_ttf, lv_font_conv)

GENERATOR = "tools/fonts/gen_gauge_fonts.py"
DRAWN_STYLES = ("rounded_ring",)
BPP = 4
COMPRESSED = False
LABEL_FONT_ID = "montserrat_500"
LABEL_RANGES = ("0x20-0x7E", "0xB0")
OUT_DIR = os.path.join(REPO_ROOT, "lib_firmware", "components", "gauge_render", "fonts")


def read_json(path):
    with io.open(path, encoding="utf-8") as handle:
        return json.load(handle)


def wanted_fonts(repo):
    """The fonts the drawn styles ask for: (name, font_id, size, symbols, ranges, value_font)."""
    sys.path.insert(0, os.path.join(REPO_ROOT, "tools"))
    import check_gauge_enums
    enums = check_gauge_enums.proto_enums(os.path.join(repo, "schema", "display.proto"))
    numbers = dict(enums.get("ValueFont", []))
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


def flatten_kerning(ttf_path, characters):
    """Rewrites the face's GPOS pair kerning as a legacy 'kern' table over `characters`.

    lv_font_conv reads kerning through opentype.js, which finds no pairs in a GPOS that keeps its
    kerning in extension lookups (Montserrat's), so its labels came out unkerned while the golden
    images and the Console, drawn by a browser, are kerned. The pairs are read here with fontTools,
    the first subtable covering a pair winning as in a shaper, and GPOS is dropped so the converter
    reads only these."""
    from fontTools.ttLib import TTFont, newTable
    from fontTools.ttLib.tables._k_e_r_n import KernTable_format_0
    font = TTFont(ttf_path)
    if "GPOS" not in font:
        return 0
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
        for subtable in lookup.SubTable:
            kind = lookup.LookupType
            if kind == 9:
                kind = subtable.ExtensionLookupType
                subtable = subtable.ExtSubTable
            if kind != 2:
                continue
            covered = subtable.Coverage.glyphs
            if subtable.Format == 1:
                for i, first in enumerate(covered):
                    if first not in wanted:
                        continue
                    for record in subtable.PairSet[i].PairValueRecord:
                        value = getattr(record.Value1, "XAdvance", 0) if record.Value1 else 0
                        if record.SecondGlyph in wanted and (first, record.SecondGlyph) not in pairs:
                            pairs[(first, record.SecondGlyph)] = value
            elif subtable.Format == 2:
                classes1 = subtable.ClassDef1.classDefs
                classes2 = subtable.ClassDef2.classDefs
                for first in covered:
                    if first not in wanted:
                        continue
                    row = subtable.Class1Record[classes1.get(first, 0)].Class2Record
                    for second in glyphs:
                        record = row[classes2.get(second, 0)]
                        value = getattr(record.Value1, "XAdvance", 0) if record.Value1 else 0
                        if (first, second) not in pairs:
                            pairs[(first, second)] = value
    table = KernTable_format_0()
    table.version = 0
    table.coverage = 1
    table.format = 0
    table.tupleIndex = None
    table.kernTable = {pair: value for pair, value in sorted(pairs.items()) if value}
    kern = newTable("kern")
    kern.version = 0
    kern.kernTables = [table]
    font["kern"] = kern
    del font["GPOS"]
    font.save(ttf_path)
    return len(table.kernTable)


def sha256(path):
    with open(path, "rb") as handle:
        return hashlib.sha256(handle.read()).hexdigest()


def registry_cpp(jobs):
    o = []
    w = o.append
    w("// Generated by %s. Do not edit." % GENERATOR)
    w("// The Gauge's compiled fonts (MANIFEST.json says from what), by ValueFont and pixel size.")
    w("")
    w('#include "obduck/gauge_render/fonts.hpp"')
    w("")
    w('extern "C" {')
    for job in jobs:
        w("extern const lv_font_t %s;" % job["name"])
    w("}")
    w("")
    w("namespace obduck {")
    w("namespace gauge_render {")
    w("namespace {")
    w("")
    w("struct FontEntry {")
    w("    // display.proto's ValueFont; 0 for the label font.")
    w("    uint8_t value_font;")
    w("    uint16_t size_px;")
    w("    const lv_font_t* font;")
    w("};")
    w("")
    w("const FontEntry FONTS[] = {")
    for job in jobs:
        w("    {%d, %d, &%s}," % (job["value_font"], job["size"], job["name"]))
    w("};")
    w("")
    w("const lv_font_t* find(uint8_t value_font, uint16_t size_px) {")
    w("    for (const FontEntry& entry : FONTS) {")
    w("        if (entry.value_font == value_font && entry.size_px == size_px) {")
    w("            return entry.font;")
    w("        }")
    w("    }")
    w("    return nullptr;")
    w("}")
    w("")
    w("}  // namespace")
    w("")
    w("const lv_font_t* compiled_value_font(uint8_t value_font, uint16_t size_px) {")
    w("    return value_font == 0 ? nullptr : find(value_font, size_px);")
    w("}")
    w("")
    w("const lv_font_t* compiled_label_font(uint16_t size_px) {")
    w("    return find(0, size_px);")
    w("}")
    w("")
    w("bool value_font_compiled(uint8_t value_font) {")
    w("    return compiled_value_font(value_font, %d) != nullptr;" % max(j["size"] for j in jobs if j["value_font"]))
    w("}")
    w("")
    w("}  // namespace gauge_render")
    w("}  // namespace obduck")
    return "\n".join(o) + "\n"


def convert(repo, jobs, out_dir, fontsource, converter):
    """Writes every font and the registry into out_dir; returns the manifest."""
    converter_package = os.path.join(os.path.dirname(os.path.realpath(converter)), "package.json")
    converter_version = read_json(converter_package)["version"]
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
            source["kerning_pairs"] = flatten_kerning(os.path.join(work, ttf_name), characters)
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
                              sha256=sha256(os.path.join(out_dir, job["name"] + ".c"))))
        registry = os.path.join(out_dir, "gauge_fonts_generated.cpp")
        with io.open(registry, "w", encoding="utf-8", newline="\n") as handle:
            handle.write(registry_cpp(jobs))
        packages = {}
        for font_id, source in sources.items():
            packages[source["package"]] = source["version"]
        import fontTools
        manifest = dict(
            generator=GENERATOR, bpp=BPP, compressed=COMPRESSED, drawn_styles=list(DRAWN_STYLES),
            lv_font_conv=converter_version, fonttools=fontTools.version, packages=dict(sorted(packages.items())),
            registry=dict(file="gauge_fonts_generated.cpp", sha256=sha256(registry)), fonts=files,
            licence="Every face is under the SIL Open Font License 1.1; each converted font is a Modified Version. "
                    "The licence texts are in the @fontsource packages (rollout/execution/gv6-font-spike.md, section 2).")
        with io.open(os.path.join(out_dir, "MANIFEST.json"), "w", encoding="utf-8", newline="\n") as handle:
            handle.write(json.dumps(manifest, indent=1) + "\n")
        return manifest
    finally:
        shutil.rmtree(work)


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
    for entry in manifest["fonts"] + [manifest["registry"]]:
        path = os.path.join(out_dir, entry["file"])
        if not os.path.isfile(path):
            problems.append("%s is missing" % entry["file"])
        elif sha256(path) != entry["sha256"]:
            problems.append("%s differs from the SHA-256 the manifest records: it was edited by hand" % entry["file"])
    expected_files = {f["file"] for f in manifest["fonts"]} | {"gauge_fonts_generated.cpp", "MANIFEST.json"}
    for name in os.listdir(out_dir):
        if name not in expected_files:
            problems.append("%s is not in the manifest" % name)
    if problems:
        for problem in problems:
            print("gen_gauge_fonts: FAIL - %s" % problem)
        print("gen_gauge_fonts: run 'python3 %s'" % GENERATOR)
        return 1
    try:
        import fontTools  # noqa: F401  (the conversion reads kerning with it)
        has_fonttools = True
    except ImportError:
        has_fonttools = False
    if not os.path.isfile(converter) or not os.path.isdir(fontsource) or not has_fonttools:
        print("gen_gauge_fonts: OK - %d fonts match the manifest and what style.json asks for" % len(manifest["fonts"]))
        print("SKIPPED: lv_font_conv, the @fontsource packages or fontTools are not installed, so the fonts were "
              "not converted again and compared. Run 'npm install --prefix tools/gauge_gen && npm install "
              "--prefix tools/fonts' and 'python3 -m pip install -r tools/fonts/requirements.txt'. Under "
              "ESP-IDF's export.sh, python3 is ESP-IDF's own, which has no fontTools.")
        return 0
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
    print("gen_gauge_fonts: OK - %d fonts converted again and identical" % len(manifest["fonts"]))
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
    total = sum(os.path.getsize(os.path.join(out_dir, f["file"])) for f in manifest["fonts"])
    print("gen_gauge_fonts: wrote %d fonts (%d bytes of C) to %s" % (len(manifest["fonts"]), total, os.path.relpath(out_dir, repo)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
