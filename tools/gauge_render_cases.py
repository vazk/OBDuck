#!/usr/bin/env python3
"""Write the golden render harness's cases for one style (GV7).

    python3 tools/gauge_render_cases.py rounded_ring build/rounded_ring_cases.txt

renders/index.json gives each golden image's kind, state, bounds, values, palette, variant and flags,
but not the channels' scales and thresholds, nor the histories a strip, gforce or xy draws. Those
are tools/gauge_gen/gen.py's sample channels and series. So this runs gen.py's own plan for the
style, records the arguments of every kind call it makes (one per image, in index.json's order),
and writes each image's case in the firmware's terms: a widget with its channels, and per channel
the state, value, peak, warning and scale end the interpreter would hand the renderer, plus the
strip samples, the gforce trail and envelope, the xy bins and reference run.

Two translations, each the firmware's reading of the same picture:

- strip: the firmware keeps 60 samples drawn across the plot (sample i at i/59 of its width); gen.py
  draws 61 points at i/60. The case resamples gen.py's series at the firmware's positions, so the
  same curve is compared. A point past the series (strip no_data) is a gap.
- gforce: the envelope is gen.py's fixed ENV, offered to the firmware's history direction by
  direction before the trail; xy's live trace is gen.py's LIVE curve offered at each bin up to the
  current x, then the current point.

The output is plain text, one `key value...` per line, read by
lib_firmware/components/gauge_render/test/golden_harness.cpp. Only the standard library is used.
"""

import io
import json
import math
import os
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO_ROOT, "tools", "gauge_gen"))

import gen  # noqa: E402

KINDS = ["dial", "number", "bar", "lamp", "dual", "columns", "gforce", "strip", "xy"]
# Each kind's defaults in gen.py's signatures, for the calls that leave flags out.
DEFAULT_FLAGS = {"dial": gen.FV, "number": gen.FV, "bar": gen.FV, "lamp": ("show_label",), "dual": gen.FV,
                 "columns": gen.FV, "gforce": ("show_value", "show_peak"), "strip": gen.FV + ("show_peak",), "xy": gen.FV}
FLAG_BITS = {"show_value": 1, "show_label": 2, "show_peak": 4, "show_level_bar": 8}
STATE_NAMES = {"value": "VALUE", "no_data": "NO_DATA", "unavailable": "UNAVAILABLE", "blocked": "BLOCKED"}
STRIP_SAMPLES = 60
XY_BINS = 51


def unit_number(text):
    sys.path.insert(0, os.path.join(REPO_ROOT, "tools"))
    import check_gauge_enums
    enums = dict(check_gauge_enums.proto_enums(os.path.join(REPO_ROOT, "schema", "display.proto"))["DisplayUnit"])
    types = json.load(io.open(os.path.join(REPO_ROOT, "schema", "gauge_catalogue", "types.json"), encoding="utf-8"))
    for quantity in types["units"].values():
        for unit_id, option in quantity["options"].items():
            if option["text"] == text and text:
                return enums["DISPLAY_UNIT_" + unit_id.upper()]
    return 0


class Recorder:
    """Wraps gen.py's kind functions and records each call made by plan() and extras()."""

    def __init__(self):
        self.calls = []
        self.depth = 0
        self.originals = {}

    def install(self):
        for kind in KINDS:
            original = getattr(gen, kind)
            self.originals[kind] = original

            def wrapper(*args, _kind=kind, _original=original, **kwargs):
                if self.depth == 0:
                    self.calls.append((_kind, args, kwargs))
                self.depth += 1
                try:
                    return _original(*args, **kwargs)
                finally:
                    self.depth -= 1
            setattr(gen, kind, wrapper)

    def uninstall(self):
        for kind, original in self.originals.items():
            setattr(gen, kind, original)


def bind(kind, args, kwargs):
    """gen.py's call -> its parameters by name, defaults filled in."""
    import inspect
    signature = inspect.signature(Recorder_originals[kind])
    bound = signature.bind(*args, **kwargs)
    bound.apply_defaults()
    return dict(bound.arguments)


Recorder_originals = {}


def judge(ch, value):
    """gen.py's cstate in the firmware's terms: (warning, beyond)."""
    if value is None:
        return False, 0
    span = float(ch["max"] - ch["min"])
    f = (value - ch["min"]) / span
    warn = ("warn_hi" in ch and value > ch["warn_hi"]) or ("warn_lo" in ch and value < ch["warn_lo"])
    beyond = 2 if f > 1 else (1 if f < 0 else 0)
    return warn, beyond


def fmt(value):
    if value is None or (isinstance(value, float) and math.isnan(value)):
        return "nan"
    return repr(float(value))


class Case:
    def __init__(self, name):
        self.lines = ["case %s" % name]

    def add(self, *items):
        self.lines.append(" ".join(str(i) for i in items))

    def channel(self, index, ch):
        parts = ["channel", index, "label=%s" % ch.get("label", "").replace(" ", "_"), "unit=%d" % unit_number(ch.get("unit_text", ""))]
        if "min" in ch:
            parts += ["min=%s" % fmt(ch["min"]), "max=%s" % fmt(ch["max"]), "decimals=%d" % ch.get("decimals", 0)]
        for key in ("warn_lo", "warn_hi", "target", "origin"):
            if key in ch:
                parts.append("%s=%s" % (key, fmt(ch[key])))
        self.add(*parts)

    def live(self, index, state, value=None, peak=None, warning=False, beyond=0):
        self.add("live", index, STATE_NAMES[state], fmt(value), fmt(peak), 1 if warning else 0, beyond)


def resample(data, positions):
    """gen.py's series (point j at j/60) at fractions `positions`; past its end is a gap."""
    out = []
    for t in positions:
        j = t * 60.0
        if j > len(data) - 1 + 1e-9:
            out.append(None)
            continue
        i = int(math.floor(j))
        if i >= len(data) - 1:
            out.append(data[-1])
            continue
        frac = j - i
        out.append(data[i] + (data[i + 1] - data[i]) * frac)
    return out


def case_for(entry, kind, a, palette_index):
    flags = a.get("flags") or DEFAULT_FLAGS[kind]
    mask = 0
    for f in flags:
        mask |= FLAG_BITS[f]
    c = Case(entry["file"])
    st = a.get("st", "value")
    c.add("kind", kind.upper())
    c.add("bounds", *[int(v) for v in a["box"]])
    c.add("palette", palette_index)
    c.add("variant", a.get("variant", 0) or 0)
    c.add("flags", mask)
    if entry["kind"] == "overlay":
        c.add("overlay", entry["state"])
    if kind in ("dial", "number", "bar", "lamp"):
        ch = a["ch"]
        c.channel(0, ch)
        v = a.get("v")
        if kind == "lamp":
            c.live(0, st, v if st == "value" else None)
        else:
            warn, beyond = judge(ch, v) if st == "value" else (False, 0)
            peak = a.get("peak")
            has_peak = "show_peak" in flags and kind in ("dial", "number") and peak is not None and st in ("value", "no_data")
            c.live(0, st, v if st == "value" else None, peak if has_peak else None, warn, beyond)
        c.add("widget_state", STATE_NAMES[st])
    elif kind in ("dual", "columns"):
        chs = a["chs"]
        sts = a.get("sts") or ["value"] * len(chs)
        vs = a.get("vs") or [None] * len(chs)
        for i, ch in enumerate(chs):
            c.channel(i, ch)
        worst = "value"
        for i, ch in enumerate(chs):
            thresholds = chs[0] if kind == "columns" else ch
            v = vs[i] if sts[i] == "value" else None
            warn, _ = judge(thresholds, v) if v is not None else (False, 0)
            _, beyond = judge(chs[0] if kind == "columns" else ch, v) if v is not None else (False, 0)
            c.live(i, sts[i], v, None, warn, beyond)
            order = ["value", "no_data", "unavailable", "blocked"]
            if order.index(sts[i]) > order.index(worst):
                worst = sts[i]
        c.add("widget_state", STATE_NAMES[worst])
    elif kind == "gforce":
        chs = a["chs"]
        for i, ch in enumerate(chs):
            c.channel(i, ch)
        v = a.get("v")
        for i in range(2):
            c.live(i, st, v[i] if st == "value" else None)
        c.add("widget_state", STATE_NAMES[st])
        if st in ("value", "no_data"):
            c.add("envelope", *[fmt(e) for e in gen.ENV])
        if st == "value":
            trail = list(a.get("trail") or [])
            c.add("trail", *[fmt(x) for p in trail for x in p])
    elif kind == "strip":
        ch = a["ch"]
        c.channel(0, ch)
        data = a.get("data")
        if st in ("value", "no_data") and data:
            positions = [i / float(STRIP_SAMPLES - 1) for i in range(STRIP_SAMPLES)]
            samples = resample(list(data), positions)
            c.add("strip", *[fmt(s) for s in samples])
            last = data[-1]
            warn, beyond = judge(ch, last) if st == "value" else (False, 0)
            peak = max(data) if "show_peak" in flags else None
            c.live(0, st, last if st == "value" else None, peak, warn, beyond)
        else:
            c.live(0, st)
        c.add("widget_state", STATE_NAMES[st])
    elif kind == "xy":
        cx, cy = a["chs"]
        c.channel(0, cx)
        c.channel(1, cy)
        upto = a.get("upto")
        gain = a.get("gain", 1.0)
        rs = [cx["min"] + (cx["max"] - cx["min"]) * i / float(XY_BINS - 1) for i in range(XY_BINS)]
        if a.get("ref", True):
            c.add("reference", *[fmt(x) for r in rs for x in (r, gen.REFRUN(r / 1000.0))])
        if st == "value":
            yv = gain * gen.LIVE(upto / 1000.0)
            warn, beyond = judge(cy, yv)
            _, beyond_x = judge(cx, upto)
            c.live(0, st, upto, None, False, beyond_x)
            c.live(1, st, yv, None, warn, beyond)
            bins = [fmt(gain * gen.LIVE(r / 1000.0)) if r <= upto else "nan" for r in rs]
            c.add("trace", *bins)
        else:
            c.live(0, st)
            c.live(1, st)
        c.add("widget_state", STATE_NAMES[st])
    c.add("end")
    return c


def main(argv):
    if len(argv) != 3:
        print(__doc__.split("\n\n")[1])
        return 2
    style_id, out_path = argv[1], argv[2]
    style = next(s for s in gen.STYLES if s["style_id"] == style_id)
    gen.set_style(style)
    renders = os.path.join(REPO_ROOT, "schema", "gauge_styles", style_id, "renders")
    index = json.load(io.open(os.path.join(renders, "index.json"), encoding="utf-8"))["images"]
    palette_ids = [p["palette_id"] for p in style["palettes"]]

    recorder = Recorder()
    recorder.install()
    Recorder_originals.update(recorder.originals)
    try:
        # The same calls gen.main() makes, in the same order.
        entries = []
        c0 = gen.C(style["palettes"][0])
        recorder.calls = []
        planned = gen.plan(c0) + gen.extras(c0)
        default_calls = list(recorder.calls)
        if len(default_calls) != len(planned):
            raise SystemExit("gauge_render_cases: %d kind calls for %d images" % (len(default_calls), len(planned)))
        for (kind, state, bounds, parts, info), call in zip(planned, default_calls):
            entries.append((kind, state, call, palette_ids[0]))
        for pal in style["palettes"][1:]:
            c = gen.C(pal)
            recorder.calls = []
            planned = gen.plan(c)
            calls = list(recorder.calls)
            for (kind, state, bounds, parts, info), call in zip(planned, calls):
                if state == "value-mid" or (kind == "lamp" and state == "value-high") or (c.mono and state == "warning"):
                    entries.append((kind, state, call, pal["palette_id"]))
    finally:
        recorder.uninstall()

    if len(entries) != len(index):
        raise SystemExit("gauge_render_cases: %d planned images, index.json lists %d" % (len(entries), len(index)))
    out = []
    for entry, (kind, state, call, palette_id) in zip(index, entries):
        if entry["kind"] != kind or entry["state"] != state or entry["palette"] != palette_id:
            raise SystemExit("gauge_render_cases: %s is not where gen.py plans it" % entry["file"])
        call_kind, args, kwargs = call
        a = bind(call_kind, args, kwargs)
        out.extend(case_for(entry, call_kind, a, palette_ids.index(palette_id)).lines)
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with io.open(out_path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write("style %s\n" % style_id)
        handle.write("\n".join(out) + "\n")
    print("gauge_render_cases: %d cases for %s" % (len(index), style_id))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
