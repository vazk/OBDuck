#!/usr/bin/env python3
"""Measure what the Gauge's value and label fonts cost in flash (GV6).

    npm install --prefix tools/gauge_gen
    npm install --prefix tools/fonts
    python3 -m pip install -r tools/fonts/requirements.txt
    python3 tools/fonts/measure_fonts.py --cc <xtensa-esp32s3-elf-gcc> --lvgl <lvgl 9.6.0 tree>

The value faces are the palettes' `font_id`s in schema/gauge_styles, read in index.json's order.
Each comes from tools/gauge_gen's pinned @fontsource package, the same WOFF2 file the golden
images and the Console use. It is turned into a TTF with fontTools, then:

- converted with lv_font_conv (pinned in tools/fonts/package.json) to an LVGL C font for the
  glyphs `0123456789.-+:` at 140, 84, 44 and 200 px, at 4 and 2 bits per pixel, compressed and
  not, and Montserrat 500 for printable ASCII plus U+00B0 at 28 and 34 px;
- compiled for the ESP32-S3 with the ESP-IDF cross compiler against LVGL's headers, so the
  figure is what the linker places in flash: every allocated section of the object file, which
  is the glyph bitmaps, the glyph descriptors, the character maps, the kerning tables and the
  font structures. Nothing is estimated;
- cut down to the same 14 glyphs with fontTools' subsetter, for LVGL's Tiny TTF.

It prints the per-face tables, the totals for the spec's options A, B and C, the subset TTF
sizes, and each face's licence line. `--json` writes the same numbers. `--spike-assets DIR`
also writes the fonts the spike firmware in tools/fonts/spike embeds.

Everything it writes goes under --work (default build/fonts), which Git ignores.
"""

import argparse
import concurrent.futures
import json
import os
import re
import shutil
import subprocess
import sys

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))

VALUE_GLYPHS = "0123456789.-+:"
# docs/18-gauge-styles.md "Fonts": the three bitmap steps, and the 200 px the canvas draws the gear
# digit and intake temperature at, which the bitmap design gives up.
VALUE_SIZES = (140, 84, 44)
EXTRA_VALUE_SIZE = 200
LABEL_FONT_ID = "montserrat_500"
LABEL_SIZES = (28, 34)
# Printable ASCII and the degree sign (docs/18-gauge-styles.md, labels).
LABEL_RANGES = ("0x20-0x7E", "0xB0")
VARIANTS = ((4, True), (4, False), (2, True), (2, False))

# The fonts the spike firmware embeds besides option A's: the 140 px face uncompressed and at
# 2 bpp, and a 200 px size, so the board can time each against the 140 px 4 bpp compressed one.
SPIKE_FACE = "nunito_800"
SPIKE_EXTRA_BITMAPS = ((140, 4, False), (140, 2, True), (200, 4, True))


def variant_key(bpp, compressed):
    return "%dbpp_%s" % (bpp, "rle" if compressed else "raw")


def read_faces(repo_root):
    """The value faces in palette order, and each style's default face (its first palette's)."""
    styles_dir = os.path.join(repo_root, "schema", "gauge_styles")
    with open(os.path.join(styles_dir, "index.json"), encoding="utf-8") as handle:
        index = json.load(handle)
    faces = []
    style_defaults = []
    for style in index["styles"]:
        with open(os.path.join(styles_dir, style["style_id"], "style.json"), encoding="utf-8") as handle:
            palettes = json.load(handle)["palettes"]
        style_defaults.append((style["style_id"], palettes[0]["font_id"]))
        for palette in palettes:
            if palette["font_id"] not in faces:
                faces.append(palette["font_id"])
    return faces, style_defaults


def font_source(fontsource_dir, font_id):
    """The @fontsource package and WOFF2 file for a font_id such as saira_condensed_700."""
    family, weight = font_id.rsplit("_", 1)
    package = family.replace("_", "-")
    package_dir = os.path.join(fontsource_dir, package)
    woff2 = os.path.join(package_dir, "files", "%s-latin-%s-normal.woff2" % (package, weight))
    if not os.path.isfile(woff2):
        raise SystemExit("%s: %s is missing. Run `npm install --prefix tools/gauge_gen`." % (font_id, woff2))
    with open(os.path.join(package_dir, "package.json"), encoding="utf-8") as handle:
        meta = json.load(handle)
    return dict(font_id=font_id, package="@fontsource/" + package, version=meta["version"],
                license=meta.get("license", "?"), woff2=woff2,
                license_file=os.path.join(package_dir, "LICENSE"))


def licence_header(license_file):
    """The copyright line(s) above the OFL text, and the Reserved Font Names they declare."""
    lines = []
    with open(license_file, encoding="utf-8") as handle:
        for line in handle:
            if line.startswith("This Font Software is licensed"):
                break
            if line.strip():
                lines.append(line.strip())
    header = " ".join(lines)
    reserved = re.findall(r"[Rr]eserved [Ff]ont [Nn]ames?:?\s*[\"'“]([^\"'”]+)[\"'”]", header)
    return header, reserved


def to_ttf(woff2, out_path):
    from fontTools.ttLib import TTFont
    font = TTFont(woff2)
    font.flavor = None
    font.save(out_path)


def subset_ttf(ttf, out_path):
    """The 14 value glyphs, no hinting, and only the kern feature, which Tiny TTF can read."""
    from fontTools import subset
    options = subset.Options()
    options.hinting = False
    options.layout_features = ["kern"]
    options.notdef_outline = False
    font = subset.load_font(ttf, options)
    subsetter = subset.Subsetter(options)
    subsetter.populate(text=VALUE_GLYPHS)
    subsetter.subset(font)
    subset.save_font(font, out_path, options)


def lv_font_conv(converter, ttf, size, bpp, compressed, name, out_c, symbols=None, ranges=()):
    command = [converter, "--font", ttf, "--size", str(size), "--bpp", str(bpp),
               "--format", "lvgl", "--lv-include", "lvgl.h", "--lv-font-name", name, "-o", out_c]
    if symbols is not None:
        command += ["--symbols", symbols]
    for item in ranges:
        command += ["-r", item]
    if not compressed:
        command.append("--no-compress")
    subprocess.run(command, check=True, capture_output=True)


def object_size(cc, lvgl, c_file):
    """(flash bytes, glyph bitmap bytes) of one font compiled for the ESP32-S3."""
    obj = c_file[:-2] + ".o"
    subprocess.run([cc, "-Os", "-DLV_CONF_SKIP=1", "-I", lvgl, "-c", c_file, "-o", obj],
                   check=True, capture_output=True)
    size_tool = re.sub(r"gcc$", "size", cc)
    nm_tool = re.sub(r"gcc$", "nm", cc)
    sections = subprocess.run([size_tool, "-A", obj], check=True, capture_output=True, text=True).stdout
    flash = 0
    for line in sections.splitlines():
        parts = line.split()
        if len(parts) >= 2 and re.match(r"^\.(rodata|data|sdata|srodata|text)", parts[0]):
            flash += int(parts[1])
    symbols = subprocess.run([nm_tool, "-S", obj], check=True, capture_output=True, text=True).stdout
    bitmap = 0
    for line in symbols.splitlines():
        parts = line.split()
        if len(parts) == 4 and parts[3] == "glyph_bitmap":
            bitmap = int(parts[1], 16)
    return flash, bitmap


def find_lvgl(repo_root):
    for candidate in ("tools/fonts/spike/managed_components/lvgl__lvgl",
                      "fw_gauge/managed_components/lvgl__lvgl"):
        path = os.path.join(repo_root, candidate)
        if os.path.isfile(os.path.join(path, "lvgl.h")):
            return path
    return None


def lvgl_version(lvgl):
    with open(os.path.join(lvgl, "include", "lvgl", "lv_version.h"), encoding="utf-8") as handle:
        text = handle.read()
    parts = [re.search(r"#define LVGL_VERSION_%s (\d+)" % key, text).group(1) for key in ("MAJOR", "MINOR", "PATCH")]
    return ".".join(parts)


def kb(value):
    return "%.1f" % (value / 1024.0)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--repo", default=REPO_ROOT)
    parser.add_argument("--fontsource", default=None,
                        help="the @fontsource directory (default tools/gauge_gen/node_modules/@fontsource)")
    parser.add_argument("--converter", default=None,
                        help="lv_font_conv (default tools/fonts/node_modules/.bin/lv_font_conv)")
    parser.add_argument("--cc", default=shutil.which("xtensa-esp32s3-elf-gcc"),
                        help="the ESP-IDF cross compiler (default: xtensa-esp32s3-elf-gcc on PATH)")
    parser.add_argument("--lvgl", default=None,
                        help="an LVGL 9.6.0 tree (default: the spike's or fw_gauge's managed component)")
    parser.add_argument("--work", default=None, help="scratch directory (default build/fonts)")
    parser.add_argument("--json", default=None, help="also write the measurements here")
    parser.add_argument("--spike-assets", default=None,
                        help="write the spike firmware's fonts here (build/font_spike_assets)")
    args = parser.parse_args(argv)

    repo = os.path.abspath(args.repo)
    fontsource = args.fontsource or os.path.join(repo, "tools", "gauge_gen", "node_modules", "@fontsource")
    converter = args.converter or os.path.join(repo, "tools", "fonts", "node_modules", ".bin", "lv_font_conv")
    work = os.path.abspath(args.work or os.path.join(repo, "build", "fonts"))
    lvgl = args.lvgl or find_lvgl(repo)
    if not os.path.isfile(converter):
        raise SystemExit("lv_font_conv is missing. Run `npm install --prefix tools/fonts`.")
    if not args.cc:
        raise SystemExit("No xtensa-esp32s3-elf-gcc on PATH: load ESP-IDF (export.sh) or pass --cc.")
    if lvgl is None:
        raise SystemExit("No LVGL tree found: build fw_gauge once so the component manager fetches it, or pass --lvgl.")
    converter_package = os.path.join(os.path.dirname(os.path.realpath(converter)), "package.json")
    with open(converter_package, encoding="utf-8") as handle:
        converter_version = json.load(handle)["version"]
    import fontTools

    faces, style_defaults = read_faces(repo)
    sources = {font_id: font_source(fontsource, font_id) for font_id in faces + [LABEL_FONT_ID]}
    for directory in ("ttf", "subset", "c"):
        os.makedirs(os.path.join(work, directory), exist_ok=True)

    for font_id, source in sources.items():
        source["ttf"] = os.path.join(work, "ttf", font_id + ".ttf")
        to_ttf(source["woff2"], source["ttf"])
    subset_bytes = {}
    for font_id in faces:
        out_path = os.path.join(work, "subset", font_id + ".ttf")
        subset_ttf(sources[font_id]["ttf"], out_path)
        subset_bytes[font_id] = os.path.getsize(out_path)

    jobs = []
    for font_id in faces:
        for size in VALUE_SIZES + (EXTRA_VALUE_SIZE,):
            for bpp, compressed in VARIANTS:
                jobs.append(dict(font_id=font_id, size=size, bpp=bpp, compressed=compressed,
                                 symbols=VALUE_GLYPHS, ranges=()))
    for size in LABEL_SIZES:
        for bpp, compressed in VARIANTS:
            jobs.append(dict(font_id=LABEL_FONT_ID, size=size, bpp=bpp, compressed=compressed,
                             symbols=None, ranges=LABEL_RANGES))

    def run(job):
        name = "%s_%d_%s" % (job["font_id"], job["size"], variant_key(job["bpp"], job["compressed"]))
        out_c = os.path.join(work, "c", name + ".c")
        lv_font_conv(converter, sources[job["font_id"]]["ttf"], job["size"], job["bpp"], job["compressed"],
                     name, out_c, job["symbols"], job["ranges"])
        job["flash"], job["bitmap"] = object_size(args.cc, lvgl, out_c)
        return job

    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        results = list(pool.map(run, jobs))
    flash = {(r["font_id"], r["size"], r["bpp"], r["compressed"]): r["flash"] for r in results}
    bitmap = {(r["font_id"], r["size"], r["bpp"], r["compressed"]): r["bitmap"] for r in results}

    def face_total(font_id, bpp, compressed, sizes=VALUE_SIZES):
        return sum(flash[(font_id, size, bpp, compressed)] for size in sizes)

    out = []
    emit = out.append
    emit("Font flash cost, measured")
    emit("lv_font_conv %s, fontTools %s, LVGL %s headers, %s -Os" % (
        converter_version, fontTools.version, lvgl_version(lvgl), os.path.basename(args.cc)))
    emit("Bytes are every allocated section of the compiled font object: bitmaps, glyph descriptors,")
    emit("character maps, kerning and the font structures. KB = 1024 bytes.")
    emit("")
    emit("Value faces, glyphs %s, flash bytes per size" % VALUE_GLYPHS)
    emit("")
    header = "| font_id | " + " | ".join("%d px %s" % (s, v) for v in ("4 bpp RLE", "4 bpp raw", "2 bpp RLE", "2 bpp raw")
                                           for s in VALUE_SIZES) + " |"
    emit(header)
    emit("|" + "---|" * (1 + 4 * len(VALUE_SIZES)))
    for font_id in faces:
        cells = [str(flash[(font_id, size, bpp, compressed)]) for bpp, compressed in VARIANTS for size in VALUE_SIZES]
        emit("| %s | %s |" % (font_id, " | ".join(cells)))
    emit("")
    emit("Per face, three sizes (140 + 84 + 44), and the 200 px size alone, in bytes")
    emit("")
    emit("| font_id | 4 bpp RLE | 4 bpp raw | 2 bpp RLE | 2 bpp raw | 200 px 4 bpp RLE | 200 px 4 bpp raw | subset TTF |")
    emit("|---|---|---|---|---|---|---|---|")
    for font_id in faces:
        emit("| %s | %d | %d | %d | %d | %d | %d | %d |" % (
            font_id, face_total(font_id, 4, True), face_total(font_id, 4, False), face_total(font_id, 2, True),
            face_total(font_id, 2, False), flash[(font_id, EXTRA_VALUE_SIZE, 4, True)],
            flash[(font_id, EXTRA_VALUE_SIZE, 4, False)], subset_bytes[font_id]))
    emit("")
    label = {(size, bpp, compressed): flash[(LABEL_FONT_ID, size, bpp, compressed)]
             for size in LABEL_SIZES for bpp, compressed in VARIANTS}
    emit("Label font %s, printable ASCII + U+00B0, flash bytes" % LABEL_FONT_ID)
    emit("")
    emit("| size | 4 bpp RLE | 4 bpp raw | 2 bpp RLE | 2 bpp raw |")
    emit("|---|---|---|---|---|")
    for size in LABEL_SIZES:
        emit("| %d px | %s |" % (size, " | ".join(str(label[(size, bpp, c)]) for bpp, c in VARIANTS)))
    label_4_rle = sum(label[(size, 4, True)] for size in LABEL_SIZES)
    label_4_raw = sum(label[(size, 4, False)] for size in LABEL_SIZES)
    emit("")

    b_faces = []
    for _style, font_id in style_defaults:
        if font_id not in b_faces:
            b_faces.append(font_id)
    totals = []

    def option(name, face_list, bpp, spec):
        rle = sum(face_total(f, bpp, True) for f in face_list)
        raw = sum(face_total(f, bpp, False) for f in face_list)
        totals.append(dict(option=name, faces=len(face_list), bpp=bpp, rle=rle, raw=raw, spec=spec))

    option("A. every palette keeps its face", faces, 4, "about 1.5 MB")
    option("B. one face per style", b_faces, 4, "about 0.6 MB")
    option("C. option A at 2 bpp", faces, 2, "about 0.8 MB")
    emit("Options, value faces at 140 + 84 + 44 px (labels not included)")
    emit("")
    emit("| option | faces | bpp | RLE (KB) | raw (KB) | spec estimate |")
    emit("|---|---|---|---|---|---|")
    for row in totals:
        emit("| %s | %d | %d | %s | %s | %s |" % (row["option"], row["faces"], row["bpp"], kb(row["rle"]),
                                                  kb(row["raw"]), row["spec"]))
    emit("")
    emit("Option B's faces, each style's first palette: %s" % ", ".join(b_faces))
    emit("Montserrat 28 + 34 px adds %s KB (4 bpp RLE) or %s KB (4 bpp raw) to each option." % (
        kb(label_4_rle), kb(label_4_raw)))
    a_200_rle = sum(flash[(f, EXTRA_VALUE_SIZE, 4, True)] for f in faces)
    a_200_raw = sum(flash[(f, EXTRA_VALUE_SIZE, 4, False)] for f in faces)
    emit("A 200 px step for all %d faces adds %s KB (4 bpp RLE) or %s KB (4 bpp raw)." % (
        len(faces), kb(a_200_rle), kb(a_200_raw)))
    emit("")
    subset_total = sum(subset_bytes.values())
    subset_b = sum(subset_bytes[f] for f in b_faces)
    emit("Subset TTF for Tiny TTF, glyphs %s, no hinting, kern feature only" % VALUE_GLYPHS)
    emit("All %d faces: %d bytes (%s KB). Option B's %d: %d bytes (%s KB). Any size, from one file." % (
        len(faces), subset_total, kb(subset_total), len(b_faces), subset_b, kb(subset_b)))
    emit("")
    emit("Sources and licences")
    emit("")
    emit("| font_id | package | licence | reserved font names | copyright |")
    emit("|---|---|---|---|---|")
    licences = {}
    for font_id in faces + [LABEL_FONT_ID]:
        source = sources[font_id]
        header_text, reserved = licence_header(source["license_file"])
        licences[font_id] = dict(package=source["package"], version=source["version"], license=source["license"],
                                 reserved_font_names=reserved, copyright=header_text)
        emit("| %s | %s@%s | %s | %s | %s |" % (font_id, source["package"], source["version"], source["license"],
                                               ", ".join(reserved) or "none", header_text))
    print("\n".join(out))

    if args.json:
        with open(args.json, "w", encoding="utf-8") as handle:
            json.dump(dict(converter=converter_version, fonttools=fontTools.version, lvgl=lvgl_version(lvgl),
                           faces=faces, option_b_faces=b_faces, results=results, subset_bytes=subset_bytes,
                           totals=totals, licences=licences), handle, indent=1)
            handle.write("\n")

    if args.spike_assets:
        write_spike_assets(os.path.abspath(args.spike_assets), converter, sources, faces, work)
    return 0


def write_spike_assets(out_dir, converter, sources, faces, work):
    """Option A's value faces at 4 bpp RLE, the labels, the spike's extra sizes of SPIKE_FACE, its
    subset TTF, and a table that makes the linker keep every one of them."""
    os.makedirs(out_dir, exist_ok=True)
    for name in os.listdir(out_dir):
        if name.endswith((".c", ".h", ".ttf")):
            os.remove(os.path.join(out_dir, name))
    fonts = []
    for font_id in faces:
        for size in VALUE_SIZES:
            fonts.append(("value_%s_%d" % (font_id, size), font_id, size, 4, True, VALUE_GLYPHS, ()))
    for size in LABEL_SIZES:
        fonts.append(("label_%s_%d" % (LABEL_FONT_ID, size), LABEL_FONT_ID, size, 4, True, None, LABEL_RANGES))
    for size, bpp, compressed in SPIKE_EXTRA_BITMAPS:
        fonts.append(("spike_%s_%d_%s" % (SPIKE_FACE, size, variant_key(bpp, compressed)), SPIKE_FACE, size, bpp,
                      compressed, VALUE_GLYPHS, ()))
    for name, font_id, size, bpp, compressed, symbols, ranges in fonts:
        lv_font_conv(converter, sources[font_id]["ttf"], size, bpp, compressed, name,
                     os.path.join(out_dir, name + ".c"), symbols, ranges)
    shutil.copyfile(os.path.join(work, "subset", SPIKE_FACE + ".ttf"), os.path.join(out_dir, "spike_value_face.ttf"))
    with open(os.path.join(out_dir, "spike_fonts.h"), "w", encoding="utf-8") as handle:
        handle.write("/* Generated by tools/fonts/measure_fonts.py --spike-assets. Do not edit. */\n")
        handle.write("#pragma once\n\n#include \"lvgl.h\"\n#include <stddef.h>\n\n")
        handle.write("#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n")
        handle.write("typedef struct {\n    const char* name;\n    const lv_font_t* font;\n} spike_font_entry_t;\n\n")
        for name, *_rest in fonts:
            handle.write("extern const lv_font_t %s;\n" % name)
        handle.write("\n/* Every bitmap font in this build, so none is discarded by the linker. */\n")
        handle.write("extern const spike_font_entry_t SPIKE_FONT_TABLE[];\nextern const size_t SPIKE_FONT_COUNT;\n")
        handle.write("#define SPIKE_VALUE_FACE_NAME \"%s\"\n" % SPIKE_FACE)
        handle.write("#define SPIKE_VALUE_FACE_COUNT %d\n" % len(faces))
        handle.write("\n#ifdef __cplusplus\n}\n#endif\n")
    with open(os.path.join(out_dir, "spike_fonts.c"), "w", encoding="utf-8") as handle:
        handle.write("/* Generated by tools/fonts/measure_fonts.py --spike-assets. Do not edit. */\n")
        handle.write("#include \"spike_fonts.h\"\n\nconst spike_font_entry_t SPIKE_FONT_TABLE[] = {\n")
        for name, *_rest in fonts:
            handle.write("    {\"%s\", &%s},\n" % (name, name))
        handle.write("};\n\nconst size_t SPIKE_FONT_COUNT = sizeof(SPIKE_FONT_TABLE) / sizeof(SPIKE_FONT_TABLE[0]);\n")
    print("\nWrote %d fonts and %s to %s" % (len(fonts), "spike_value_face.ttf", out_dir))


if __name__ == "__main__":
    sys.exit(main())
