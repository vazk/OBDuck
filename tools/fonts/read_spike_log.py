#!/usr/bin/env python3
"""Read the GV6 font spike's result block from a console log and print it as tables.

    python3 tools/fonts/read_spike_log.py spike.log
    python3 tools/fonts/read_spike_log.py --port /dev/cu.usbmodemXXXX     # ESP-IDF's Python, for pyserial

The spike (tools/fonts/spike) prints one block between `=== FONT_SPIKE BEGIN 1 ===` and
`=== FONT_SPIKE END ===`, and the same block again every 10 seconds. Each line inside is a
record name followed by key=value pairs. The last complete block in the log is the one read;
any log prefix before a record name is ignored. With --port it opens the Gauge's USB port, which
resets the board into the spike, and reads until one block is complete.
"""

import argparse
import re
import sys

BEGIN = "=== FONT_SPIKE BEGIN 1 ==="
END = "=== FONT_SPIKE END ==="
RECORDS = ("meta", "heap", "glyph", "render", "full", "steady", "pool", "stack")
RECORD_LINE = re.compile(r"(?:^|\s)(%s)((?:\s+[a-z_0-9]+=\S*)+)\s*$" % "|".join(RECORDS))
PAIR = re.compile(r"([a-z_0-9]+)=(\S*)")


class SpikeLogError(Exception):
    pass


def parse_value(text):
    if re.fullmatch(r"-?\d+", text):
        return int(text)
    return text


def last_block(lines):
    """The lines of the last complete block, or raise SpikeLogError."""
    block = None
    current = None
    for raw in lines:
        line = raw.rstrip("\r\n")
        if BEGIN in line:
            current = []
        elif END in line:
            if current is not None:
                block = current
            current = None
        elif current is not None:
            current.append(line)
    if block is None:
        raise SpikeLogError("no complete FONT_SPIKE block in the log")
    return block


def parse_block(lines):
    """{record: [dict, ...]} for one block's lines."""
    parsed = {name: [] for name in RECORDS}
    for line in lines:
        match = RECORD_LINE.search(line)
        if match is None:
            continue
        parsed[match.group(1)].append({key: parse_value(value) for key, value in PAIR.findall(match.group(2))})
    if not parsed["meta"]:
        raise SpikeLogError("the block has no meta record")
    return parsed


def ms(us):
    return "%.2f" % (us / 1000.0)


def table(header, rows):
    out = ["| " + " | ".join(header) + " |", "|" + "---|" * len(header)]
    out += ["| " + " | ".join(str(cell) for cell in row) + " |" for row in rows]
    return out


def report(parsed):
    meta = parsed["meta"][0]
    out = ["Font spike on the board: LVGL %s, %s MHz, panel %s, value face %s" % (
        meta.get("lvgl"), meta.get("cpu_mhz"), meta.get("panel"), meta.get("face"))]
    out.append("Subset TTF %s B, Tiny TTF cache %s glyphs per font, %s bitmap fonts linked (%s value faces), "
               "LVGL pools: %s B internal + %s B PSRAM" % (
                   meta.get("ttf_bytes"), meta.get("ttf_cache_glyphs"), meta.get("bitmap_fonts"),
                   meta.get("value_faces"), meta.get("lv_pool_bytes"), meta.get("psram_pool_bytes")))
    if meta.get("done") != 1:
        out.append("WARNING: the spike did not finish its measurements.")
    out.append("")
    out.append("Glyphs, all 14 through the font API (ms; first = Tiny TTF rasterising, cached = from its cache)")
    out += table(("font", "px", "first, 14", "first, worst", "cached, 14", "cached, worst", "font B", "cache B",
                  "largest glyph px"),
                 [(g["font"], g["size"], ms(g["first_total_us"]), ms(g["first_max_us"]), ms(g["cached_total_us"]),
                   ms(g["cached_max_us"]), g["font_bytes"], g["cache_bytes"], g["largest_box_px"])
                  for g in parsed["glyph"]])
    out.append("")
    out.append("Labels (ms; render = drawing only, frame = the whole frame to the panel)")
    out += table(("font", "px", "text", "first render", "render avg", "render worst", "frame avg", "frame worst",
                  "w x h"),
                 [(r["font"], r["size"], r["text"], ms(r["first_us"]), ms(r["render_avg_us"]),
                   ms(r["render_max_us"]), ms(r["frame_avg_us"]), ms(r["frame_max_us"]), "%sx%s" % (r["w"], r["h"]))
                  for r in parsed["render"]])
    out.append("")
    out.append("Full-screen redraw with one 140 px value (ms)")
    out += table(("font", "px", "render avg", "frame avg", "frame worst"),
                 [(f["font"], f["size"], ms(f["render_avg_us"]), ms(f["frame_avg_us"]), ms(f["frame_max_us"]))
                  for f in parsed["full"]])
    out.append("")
    out.append("Steady state: changing values from warm fonts")
    out += table(("font", "px", "frames", "frame avg ms", "LVGL allocs", "of them PSRAM", "LVGL bytes",
                  "LVGL used change", "LVGL blocks change", "LVGL peak change", "internal heap change",
                  "PSRAM heap change", "internal min change"),
                 [(s["font"], s["size"], s["frames"], ms(s["frame_avg_us"]), s["lv_allocs"], s["lv_allocs_psram"],
                   s["lv_alloc_bytes"], s["lv_used_delta"], s["lv_blocks_delta"], s["lv_peak_delta"],
                   s["internal_free_delta"], s["psram_free_delta"], s["internal_min_delta"])
                  for s in parsed["steady"]])
    out.append("")
    out.append("System heap (bytes)")
    out += table(("when", "internal free", "internal largest", "internal min", "PSRAM free", "PSRAM min"),
                 [(h["when"], h["internal_free"], h["internal_largest"], h["internal_min"], h["psram_free"],
                   h["psram_min"]) for h in parsed["heap"]])
    out.append("")
    for pool in parsed["pool"]:
        out.append("LVGL memory at the end: %s B used of %s, peak %s B. Tiny TTF fonts and caches at 44, 84 and "
                   "140 px: %s B." % (pool["lv_used"], pool["lv_total"], pool["lv_peak"],
                                      pool["ttf_cache_bytes_44_84_140"]))
    for stack in parsed["stack"]:
        out.append("Main task stack never used: %s B. Flush timeouts: %s." % (stack["main_free_bytes"],
                                                                          stack["flush_timeouts"]))
    steady = parsed["steady"]
    if steady:
        quiet = all(s["internal_free_delta"] == 0 and s["psram_free_delta"] == 0 and s["internal_min_delta"] == 0
                    for s in steady)
        settled = all(s["lv_used_delta"] == 0 and s["lv_blocks_delta"] == 0 and s["lv_peak_delta"] == 0
                      for s in steady)
        out.append("System heap unchanged across every steady run: %s. LVGL's pools back where they started, "
                   "peak not raised: %s." % ("yes" if quiet else "NO", "yes" if settled else "NO"))
    return "\n".join(out)


def read_port(port, timeout_s):
    import serial  # pyserial, which ESP-IDF's Python carries
    import time
    lines = []
    deadline = time.monotonic() + timeout_s
    with serial.Serial(port, 115200, timeout=1) as handle:
        while time.monotonic() < deadline:
            raw = handle.readline()
            if not raw:
                continue
            line = raw.decode("utf-8", "replace")
            lines.append(line)
            if END in line and any(BEGIN in earlier for earlier in lines):
                return lines
    raise SpikeLogError("no complete block from %s within %d s" % (port, timeout_s))


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("log", nargs="?", help="a captured console log ('-' for stdin)")
    source.add_argument("--port", help="read the Gauge's USB serial port instead")
    parser.add_argument("--timeout", type=int, default=120, help="seconds to wait on --port")
    parser.add_argument("--save", help="with --port, also write what was read here")
    args = parser.parse_args(argv)
    try:
        if args.port:
            lines = read_port(args.port, args.timeout)
            if args.save:
                with open(args.save, "w", encoding="utf-8") as handle:
                    handle.writelines(lines)
        elif args.log == "-":
            lines = sys.stdin.readlines()
        else:
            with open(args.log, encoding="utf-8", errors="replace") as handle:
                lines = handle.readlines()
        print(report(parse_block(last_block(lines))))
    except SpikeLogError as error:
        print("read_spike_log: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
