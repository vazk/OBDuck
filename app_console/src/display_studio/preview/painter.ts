// The preview's painter: a widget's scene -> its primitives, by its style's tables.
//
// This is the Console's port of the firmware's painter (`gauge_render/src/painter.cpp`), which is a
// port of `tools/gauge_gen/gen.py`, the program that draws the golden images. Every ratio, size
// step, font step and part colour comes from GV5's generated tables (`gauge_styles_generated.ts`);
// the shapes, and the few fixed pixel sizes gen.py draws with, follow gen.py kind by kind. Unlike
// the firmware today, it draws every indicator mode the tables name: the fill arc, the segments
// of `led_segments`, the tick fan of `tick_scale`, the needle and printed scale of `needle_dial`,
// the glow layers of `glow_arc`, square caps, thin bars with a pointer, and the strip's fill, line,
// stepped and bar plots. The primitives are sorted into the kind's draw order before they return.
//
// It decides nothing about the data. The scene says each channel's state, value, warning and scale
// end; a state other than `value` has no value to draw.

import type { Part, KindTables, StyleTables, ColorSource, BlendName } from "./gauge_styles_generated";
import {
    arc_step,
    bar_count,
    dash_on,
    fraction,
    origin_of,
    pick_step,
    polar,
    radial_frame,
    round_ends,
    py_mod,
    shown_parts,
    snap_angle,
    snap_fraction,
    type ScenePalette
} from "./geometry";
import type { Anchor, Cap, Dash, Prim } from "./prims";
import { xy_bin_x, XY_BINS, type ChannelSpec, type WidgetScene } from "./scene";

/** gen.py draws these at fixed sizes, not from a step. */
const GFORCE_RING_LABEL_PX = 24;
const GFORCE_UNIT_PX = 28;
const XY_AXIS_LABEL_PX = 24;
const NEEDLE_UNIT_PX = 24;
/** gen.py's REF: the bar's glow is widened by a ratio of the panel, not of the bar. */
const REF_PX = 466;

const format_value = (value: number, decimals: number): string => value.toFixed(Math.max(0, Math.min(3, decimals)));

const kind_tables = (t: StyleTables, kind: WidgetScene["kind"]): KindTables<unknown> => t.kinds[kind] as KindTables<unknown>;

/** The painter's working state for one widget: its scene, its tables and the list it fills. */
class Ctx {
    readonly s: WidgetScene;
    readonly t: StyleTables;
    readonly k: KindTables<unknown>;
    readonly out: Prim[] = [];
    readonly show: ReadonlySet<string> | null;

    constructor(scene: WidgetScene) {
        this.s = scene;
        this.t = scene.tables;
        this.k = kind_tables(scene.tables, scene.kind);
        this.show = shown_parts(this.k.size_steps, scene.w, scene.h);
    }

    get palette(): ScenePalette {
        return this.s.palette;
    }

    shows(name: string): boolean {
        return this.show === null || this.show.has(name);
    }

    /** The style's caps on arcs and straight ends. */
    cap(): Cap {
        return this.t.kinds.dial.geometry.end_caps === "round" ? "round" : "butt";
    }

    source(source: ColorSource): string {
        if (source.kind === "role") {
            return this.palette.roles[source.name];
        }
        if (source.kind === "blend") {
            return this.palette.blends[source.name] ?? this.palette.roles.warning;
        }
        return this.palette.roles.foreground;
    }

    /** A part's colour by the kind's draw order: its base, or what replaces it. */
    color(part: Part, warn = false, no_data = false, alternate = false, blocked = false): string {
        const step = this.k.draw_order.find((candidate) => candidate.part === part);
        if (step === undefined) {
            return this.palette.roles.foreground;
        }
        const rule = step.color;
        if (blocked && rule.blocked !== null) {
            return this.source(rule.blocked);
        }
        if (no_data && rule.no_data !== null) {
            return this.source(rule.no_data);
        }
        if (warn && rule.warning !== null) {
            return this.source(rule.warning);
        }
        if (alternate && rule.alternate !== null) {
            return this.source(rule.alternate);
        }
        return this.source(rule.base);
    }

    /** A glow layer's colour: the indicator's role blended over the background. */
    glow_color(layer: string, role: "accent" | "accent2" | "warning"): string {
        return this.palette.blends[`${layer}_${role}` as BlendName] ?? this.palette.roles[role];
    }

    value_px(target: number): number {
        return pick_step(this.t.type.value_px, target);
    }

    label_px(target: number): number {
        return pick_step(this.t.type.label_px, target);
    }

    // --- primitives ----------------------------------------------------------------------------

    arc(part: Part, instance: number, cx: number, cy: number, r: number, w: number, a0: number, a1: number, color: string, cap: Cap, dash: Dash | null = null): void {
        this.out.push({ type: "arc", part, instance, color, cx, cy, r, w, a0, a1, cap, dash });
    }

    line(part: Part, instance: number, x0: number, y0: number, x1: number, y1: number, color: string, w: number, cap: Cap, dash: Dash | null = null): void {
        this.out.push({ type: "line", part, instance, color, x0, y0, x1, y1, w, cap, dash });
    }

    polygon(part: Part, instance: number, points: readonly (readonly [number, number])[], color: string): void {
        this.out.push({ type: "polygon", part, instance, color, points });
    }

    disc(part: Part, instance: number, cx: number, cy: number, r: number, color: string): void {
        this.out.push({ type: "disc", part, instance, color, cx, cy, r });
    }

    rect(part: Part, instance: number, x: number, y: number, w: number, h: number, color: string): void {
        this.out.push({ type: "rect", part, instance, color, x, y, w, h });
    }

    path(part: Part, instance: number, points: readonly (readonly [number, number])[], color: string, options: {
        mode?: "stroke" | "fill"; w?: number; cap?: Cap; join?: "round" | "miter"; dash?: Dash | null; closed?: boolean; base_y?: number;
    } = {}): void {
        this.out.push({
            type: "path", part, instance, color, points,
            mode: options.mode ?? "stroke", w: options.w ?? 0, cap: options.cap ?? "butt", join: options.join ?? "miter",
            dash: options.dash ?? null, closed: options.closed ?? false, base_y: options.base_y ?? 0
        });
    }

    /** needle_dial's numerals (D-106): the palette's value face at the largest numeral step not
     * above `target`, centred on (x, y) as a value is. */
    numeral(part: Part, instance: number, x: number, y: number, text: string, target: number, color: string): void {
        const px = pick_step(this.t.type.numeral_px, target);
        this.out.push({ type: "text", part, instance, color, x, y: y + px * this.t.type.baseline_of_size, anchor: "middle", face: "value", size: px, text });
    }

    /** gen.py's c.tl: label-font text whose baseline is `baseline`. */
    label(part: Part, instance: number, x: number, baseline: number, text: string, px: number, color: string, anchor: Anchor = "middle"): void {
        this.out.push({ type: "text", part, instance, color, x, y: baseline, anchor, face: "label", size: px, text });
    }

    /** gen.py's c.value: value text centred on `y`. A single-hue palette draws a warning value
     * inverted, as background text on a foreground box. */
    value(part: Part, instance: number, x: number, y: number, text: string, px: number, no_data: boolean, warn: boolean, anchor: Anchor = "middle"): void {
        const baseline = y + px * this.t.type.baseline_of_size;
        if (warn && this.palette.single_hue) {
            const wd = text.length * px * 0.62 + 20;
            const x0 = anchor === "middle" ? x - wd / 2 : anchor === "end" ? x - wd + 10 : x - 10;
            this.rect(part, instance + 100, x0, y - px * 0.47, wd, px * 0.94, this.palette.roles.foreground);
            this.out.push({ type: "text", part, instance, color: this.palette.roles.background, x, y: baseline, anchor, face: "value", size: px, text });
            return;
        }
        this.out.push({ type: "text", part, instance, color: this.color(part, warn, no_data), x, y: baseline, anchor, face: "value", size: px, text });
    }

    /** The unavailable mark: one diagonal line in muted across the widget. */
    slash(part: Part, cx: number, cy: number, s: number): void {
        const g = this.t.kinds.dial.geometry.unavailable_mark;
        const d = (g.half_span_ratio ?? 0.25) * s;
        this.line(part, 0, cx - d, cy + d, cx + d, cy - d, this.color(part), Math.max(3, (g.width_ratio ?? 0.013) * s), "round");
    }

    /** The warning edge band: a ring 2 to 9 px inside the edge. */
    edge_band(cx: number, cy: number, s: number): void {
        if (!this.s.band_on) {
            return;
        }
        const g = this.t.kinds.dial.geometry.edge_band;
        const w = (g.width_ratio ?? 0.015) * s;
        this.arc("edge_band", 0, cx, cy, s / 2 - (g.outer_inset_ratio ?? 0.004) * s - w / 2, w, 0, 360, this.color("edge_band"), "butt");
    }

    /** A triangle pointing along angle `a`, tip at `r_tip`, base `2 hw` wide at `r_base`. */
    tri(part: Part, instance: number, cx: number, cy: number, a: number, r_tip: number, r_base: number, hw: number, color: string): void {
        const [tx, ty] = polar(cx, cy, r_tip, a);
        const [bx, by] = polar(cx, cy, r_base, a);
        const px = Math.cos((a + 90) * Math.PI / 180) * hw;
        const py = Math.sin((a + 90) * Math.PI / 180) * hw;
        this.polygon(part, instance, [[tx, ty], [bx + px, by + py], [bx - px, by - py]], color);
    }

    /** gen.py's ring(): one arc in the style's indicator mode. `base` is the sweep start, so the
     * segment or tick pattern lines up with the track's; `step` is arc_step() of the sweep, null in
     * the fill and needle modes. */
    ring(part: Part, instance: number, cx: number, cy: number, r: number, a0: number, a1: number, color: string, w: number, base: number, step: number | null): void {
        if (a1 - a0 < 0.05) {
            return;
        }
        if (step !== null) {
            const unit = step * Math.PI / 180 * r;
            const on = dash_on(this.t, unit);
            this.arc(part, instance, cx, cy, r, w, a0, a1, color, "butt", { on, off: unit - on, offset: py_mod((a0 - base) * Math.PI / 180 * r, unit), pitch: true });
            return;
        }
        this.arc(part, instance, cx, cy, r, w, a0, a1, color, this.cap());
    }

    /** gen.py's seg_line(): a straight piece in the style's mode; (tx0, ty0) and `tlen` are the
     * track's start and length, so the pattern lines up and holds as many blocks or ticks as the
     * length does. */
    seg(part: Part, instance: number, x0: number, y0: number, x1: number, y1: number, color: string, w: number, tx0: number, ty0: number, tlen: number): void {
        if (Math.hypot(x1 - x0, y1 - y0) < 0.05) {
            return;
        }
        const count = bar_count(this.t, tlen);
        if (count !== null) {
            const unit = tlen / count;
            const on = dash_on(this.t, unit);
            const dash: Dash = { on, off: unit - on, offset: py_mod(Math.hypot(x0 - tx0, y0 - ty0), unit), pitch: true };
            this.line(part, instance, x0, y0, x1, y1, color, w, "butt", dash);
            return;
        }
        this.line(part, instance, x0, y0, x1, y1, color, w, this.cap());
    }

    /** gen.py's hbar(): a horizontal bar from x0 to x1, inset by round caps. */
    hbar(part: Part, instance: number, x0: number, x1: number, y: number, th: number, color: string, tx0: number | null = null, tlen: number | null = null): void {
        const ins = round_ends(this.t) ? th / 2 : 0;
        const a = x0 + ins;
        const b = Math.max(a, x1 - ins);
        this.seg(part, instance, a, y, b, y, color, th, (tx0 ?? x0) + ins, y, (tlen ?? x1 - x0) - 2 * ins);
    }

    /** The glow layers of `glow_arc` behind an arc, widened by a ratio of `s`. */
    glow_arcs(part: Part, cx: number, cy: number, r: number, a0: number, a1: number, w: number, role: "accent" | "accent2" | "warning", s: number): void {
        if (a1 - a0 <= 0.3) {
            return;
        }
        this.t.kinds.dial.geometry.glow_layers.forEach((layer, index) => {
            const name = layer.part ?? "glow_outer";
            const layer_part = (part === "glow_outer" ? name : part) as Part;
            this.arc(layer_part, index, cx, cy, r, w + 2 * (layer.width_add_ratio ?? 0) * s, a0, a1, this.glow_color(name, role), "round");
        });
    }
}

const has = (value: number | null): value is number => value !== null && Number.isFinite(value);

// --- dial --------------------------------------------------------------------------------------

const paint_needle_dial = (c: Ctx): void => {
    const s = c.s;
    const g = c.t.kinds.dial.geometry;
    const v = g.variants[s.variant === 1 ? 1 : 0]!;
    const n = g.needle!;
    const ticks = g.ticks!;
    const ch = s.spec[0]!;
    const live = s.live[0]!;
    const { s: S, cx, cy, top } = radial_frame(s.x, s.y, s.w, s.h);
    const ro = S / 2 - (g.inset_ratio ?? 0) * S;
    const a0 = v.sweep_start_deg ?? 150;
    const a1 = (v.sweep_end_deg ?? 30) + 360;
    const ang = (f: number): number => a0 + f * (a1 - a0);
    const fr = (value: number): number => fraction(ch.minimum, ch.maximum, value);
    const ls = c.label_px((g.label_h_ratio ?? 0) * S);
    const ly = top + (v.label_cy ?? 0) * S + ls * 0.36;
    const show_label = s.flags.show_label && c.shows("label");
    const st = live.state;
    if (st === "unavailable") {
        c.slash("unavailable_mark", cx, cy, S);
        if (show_label) {
            c.label("label", 0, cx, ly, ch.label, ls, c.color("label"));
        }
        return;
    }
    const majors = s.variant === 1 ? ticks.major_count_variant_1 ?? 5 : ticks.major_count_variant_0 ?? 7;
    const per = (ticks.minor_per_major ?? 4) + 1;
    const total = (majors - 1) * per;
    for (let i = 0; i <= total; i++) {
        const a = a0 + (a1 - a0) * i / total;
        const major = i % per === 0;
        const length = (major ? ticks.major_length_ratio ?? 0 : ticks.minor_length_ratio ?? 0) * S;
        const [ax, ay] = polar(cx, cy, ro, a);
        const [bx, by] = polar(cx, cy, ro - length, a);
        if (major) {
            c.line("ticks_major", i, ax, ay, bx, by, c.color("ticks_major"), ticks.major_width_px ?? 7, "butt");
        } else {
            c.line("ticks_minor", i, ax, ay, bx, by, c.color("ticks_minor"), ticks.minor_width_px ?? 3, "butt");
        }
    }
    const rs = ro - (g.scale_arc?.r_inset_ratio ?? 0) * S;
    const sw = (g.scale_arc?.width_ratio ?? 0) * S;
    if (has(ch.warn_hi)) {
        c.arc("warning_band_hi", 0, cx, cy, rs, sw, ang(fr(ch.warn_hi)), a1, c.color("warning_band_hi"), "butt");
    }
    if (has(ch.warn_lo)) {
        c.arc("warning_band_lo", 0, cx, cy, rs, sw, a0, ang(fr(ch.warn_lo)), c.color("warning_band_lo"), "butt");
    }
    if (c.shows("tick_labels")) {
        const count = s.variant === 1 ? ticks.numerals_variant_1 ?? 3 : ticks.numerals_variant_0 ?? 4;
        const thousands = Math.max(Math.abs(ch.minimum), Math.abs(ch.maximum)) >= 1000;
        for (let i = 0; i < count; i++) {
            const f = i / (count - 1);
            const value = ch.minimum + f * (ch.maximum - ch.minimum);
            const [nx, ny] = polar(cx, cy, ro - (ticks.numeral_r_inset_ratio ?? 0) * S, ang(f));
            c.numeral("tick_labels", i, nx, ny, format_value(thousands ? value / 1000 : value, 0), (ticks.numeral_h_ratio ?? 0) * S * c.palette.value_scale, c.color("tick_labels"));
        }
    }
    const hub = (): void => {
        c.disc("hub", 0, cx, cy, (n.hub_r_ratio ?? 0) * S, c.color("hub"));
        c.disc("hub_dot", 0, cx, cy, (n.hub_dot_r_ratio ?? 0) * S, c.color("hub_dot"));
    };
    if (st === "blocked") {
        hub();
        return;
    }
    if (has(ch.target)) {
        const major = ticks.major_length_ratio ?? 0;
        c.tri("target_marker", 0, cx, cy, ang(fr(ch.target)), ro - (major + 0.045) * S, ro - (major + 0.005) * S, 0.022 * S, c.color("target_marker"));
    }
    if (s.flags.show_peak && has(live.peak) && c.shows("peak_marker")) {
        const k = g.peak_marker;
        const rt = ro - (k.gap_ratio ?? 0) * S;
        c.tri("peak_marker", 0, cx, cy, ang(fr(live.peak)), rt, rt - (k.height_ratio ?? 0) * S, (k.half_width_ratio ?? 0) * S, c.color("peak_marker"));
    }
    let warn = false;
    let text = "---";
    if (st === "value" && has(live.value)) {
        warn = live.warning;
        text = format_value(live.value, ch.decimals);
        const a = ang(fr(live.value));
        const o = ang(fr(origin_of(ch.minimum, ch.maximum, ch.origin)));
        const [fa, fb] = o < a ? [o, a] : [a, o];
        if (fb - fa > 0.3) {
            c.arc("value_arc", 0, cx, cy, rs, sw, fa, fb, c.color("value_arc", warn), "butt");
        }
        const rt = ro - (n.tip_inset_ratio ?? 0) * S;
        const [t1x, t1y] = polar(cx, cy, rt, a);
        const [tbx, tby] = polar(cx, cy, -(n.tail_ratio ?? 0) * S, a);
        const px = Math.cos((a + 90) * Math.PI / 180);
        const py = Math.sin((a + 90) * Math.PI / 180);
        const bh = (n.base_half_width_ratio ?? 0) * S;
        const th = (n.tip_half_width_ratio ?? 0) * S;
        c.polygon("needle", 0, [[tbx + px * bh, tby + py * bh], [tbx - px * bh, tby - py * bh], [t1x - px * th, t1y - py * th], [t1x + px * th, t1y + py * th]], c.color("needle", warn));
        if (live.beyond !== "inside") {
            const k = g.over_range_chevron;
            const above = live.beyond === "above";
            const aa = above ? a1 + (k.offset_deg ?? 7) : a0 - (k.offset_deg ?? 7);
            const d = above ? 4 : -4;
            const [tx, ty] = polar(cx, cy, ro - 0.04 * S, aa + d);
            const [bx, by] = polar(cx, cy, ro - 0.04 * S, aa - d);
            const dx = Math.cos(aa * Math.PI / 180) * (k.half_width_ratio ?? 0.03) * S;
            const dy = Math.sin(aa * Math.PI / 180) * (k.half_width_ratio ?? 0.03) * S;
            c.polygon("over_range_chevron", 0, [[tx, ty], [bx + dx, by + dy], [bx - dx, by - dy]], c.color("over_range_chevron"));
        }
    }
    hub();
    if (warn) {
        c.edge_band(cx, cy, S);
    }
    if (s.flags.show_value) {
        const vsz = c.value_px((g.value_h_ratio ?? 0) * S * c.palette.value_scale);
        const vy = top + (v.value_cy ?? 0) * S;
        c.value("value", 0, cx, vy, text, vsz, st === "no_data", warn);
        if (c.shows("unit") && st === "value") {
            c.label("unit", 0, cx + text.length * vsz * 0.27 + 8, vy + vsz * c.t.type.baseline_of_size, ch.unit_text, NEEDLE_UNIT_PX, c.color("unit"), "start");
        }
    }
    if (show_label) {
        c.label("label", 0, cx, ly, ch.label, ls, c.color("label"));
    }
};

const paint_dial = (c: Ctx): void => {
    const g = c.t.kinds.dial.geometry;
    if (g.indicator_mode === "needle" && g.needle !== null && g.ticks !== null) {
        paint_needle_dial(c);
        return;
    }
    const s = c.s;
    const v = g.variants[s.variant === 1 ? 1 : 0]!;
    const ch = s.spec[0]!;
    const live = s.live[0]!;
    const { s: S, cx, cy, top } = radial_frame(s.x, s.y, s.w, s.h);
    const tw = (g.track_width_ratio ?? 0) * S;
    const iw = (g.indicator_width_ratio ?? 0) * S;
    const wm = Math.max(tw, iw);
    const r = S / 2 - (g.inset_ratio ?? 0) * S - wm / 2;
    const a0 = v.sweep_start_deg ?? 135;
    const a1 = (v.sweep_end_deg ?? 45) + 360;
    const ang = (f: number): number => a0 + f * (a1 - a0);
    const fr = (value: number): number => fraction(ch.minimum, ch.maximum, value);
    const step = arc_step(c.t, r, a1 - a0);
    const snap = (a: number): number => snap_angle(a, a0, step);
    const ls = c.label_px((g.label_h_ratio ?? 0) * S);
    const show_label = s.flags.show_label && c.shows("label");
    const st = live.state;
    const label_at = top + (v.label_cy ?? 0) * S + ls * 0.36;
    if (st === "unavailable") {
        c.slash("unavailable_mark", cx, cy, S);
        if (show_label) {
            c.label("label", 0, cx, label_at, ch.label, ls, c.color("label"));
        }
        return;
    }
    c.ring("track", 0, cx, cy, r, a0, a1, c.color("track"), tw, a0, step);
    if (has(ch.warn_hi)) {
        c.ring("warning_band_hi", 0, cx, cy, r, snap(ang(fr(ch.warn_hi))), a1, c.color("warning_band_hi"), tw, a0, step);
    }
    if (has(ch.warn_lo)) {
        c.ring("warning_band_lo", 0, cx, cy, r, a0, snap(ang(fr(ch.warn_lo))), c.color("warning_band_lo"), tw, a0, step);
    }
    if (st === "blocked") {
        return;
    }
    let warn = false;
    if (st === "value" && has(live.value)) {
        warn = live.warning;
        const col = c.color("indicator", warn);
        const o = snap(ang(fr(origin_of(ch.minimum, ch.maximum, ch.origin))));
        const e = snap(ang(fr(live.value)));
        const [fa, fb] = o < e ? [o, e] : [e, o];
        c.glow_arcs("glow_outer", cx, cy, r, fa, fb, iw, warn ? "warning" : "accent", S);
        if (fb - fa > 0.3) {
            c.ring("indicator", 0, cx, cy, r, fa, fb, col, iw, a0, step);
        } else if (step === null) {
            const [ix, iy] = polar(cx, cy, r, fa);
            c.disc("indicator", 1, ix, iy, iw / 2, col);
        }
        if (live.beyond !== "inside") {
            const k = g.over_range_chevron;
            const above = live.beyond === "above";
            const a = above ? a1 + (k.offset_deg ?? 7) : a0 - (k.offset_deg ?? 7);
            const d = above ? 4 : -4;
            const [tx, ty] = polar(cx, cy, r, a + d);
            const [bx, by] = polar(cx, cy, r, a - d);
            const dx = Math.cos(a * Math.PI / 180) * (k.half_width_ratio ?? 0.03) * S;
            const dy = Math.sin(a * Math.PI / 180) * (k.half_width_ratio ?? 0.03) * S;
            c.polygon("over_range_chevron", 0, [[tx, ty], [bx + dx, by + dy], [bx - dx, by - dy]], c.color("over_range_chevron"));
        }
    }
    const og = origin_of(ch.minimum, ch.maximum, ch.origin);
    if (og > ch.minimum) {
        const z = g.zero_mark;
        const [ax, ay] = polar(cx, cy, r + wm / 2 + (z.outer_ratio ?? 0) * S, ang(fr(og)));
        const [bx, by] = polar(cx, cy, r - wm / 2 - (z.inner_ratio ?? 0) * S, ang(fr(og)));
        c.line("zero_mark", 0, ax, ay, bx, by, c.color("zero_mark"), z.width_px ?? 5, "butt");
    }
    if (has(ch.target)) {
        const t = g.target_marker;
        const [ax, ay] = polar(cx, cy, r + wm / 2 + (t.overshoot_ratio ?? 0) * S, ang(fr(ch.target)));
        const [bx, by] = polar(cx, cy, r - wm / 2 - (t.overshoot_ratio ?? 0) * S, ang(fr(ch.target)));
        c.line("target_marker", 0, ax, ay, bx, by, c.color("target_marker"), t.width_px ?? 6, "butt");
    }
    const has_peak = s.flags.show_peak && has(live.peak);
    if (has_peak && c.shows("peak_marker")) {
        const k = g.peak_marker;
        const rt = r - wm / 2 - (k.gap_ratio ?? 0) * S;
        c.tri("peak_marker", 0, cx, cy, ang(fr(live.peak!)), rt, rt - (k.height_ratio ?? 0) * S, (k.half_width_ratio ?? 0) * S, c.color("peak_marker"));
    }
    if (warn) {
        c.edge_band(cx, cy, S);
    }
    const text = st === "no_data" || !has(live.value) ? "---" : format_value(live.value, ch.decimals);
    if (s.flags.show_value) {
        c.value("value", 0, cx, top + (v.value_cy ?? 0) * S, text, c.value_px((g.value_h_ratio ?? 0) * S * c.palette.value_scale), st === "no_data", warn);
    }
    if (show_label) {
        c.label("label", 0, cx, label_at, ch.label, ls, c.color("label"));
    }
    if (s.flags.show_value && c.shows("unit")) {
        c.label("unit", 0, cx, top + (v.unit_cy ?? 0) * S + ls * 0.36, ch.unit_text, ls, c.color("unit"));
    }
    if (s.flags.show_value && has_peak && c.shows("secondary")) {
        const ss = c.label_px((g.secondary_h_ratio ?? 0) * S);
        c.label("secondary", 0, cx, top + (v.secondary_cy ?? 0) * S + ss * 0.36, `PK ${format_value(live.peak!, ch.decimals)}`, ss, c.color("secondary"));
    }
};

// --- number ------------------------------------------------------------------------------------

const paint_number = (c: Ctx): void => {
    const s = c.s;
    const g = c.t.kinds.number.geometry;
    const ch = s.spec[0]!;
    const live = s.live[0]!;
    const { x, y, w, h } = s;
    const cx = x + w / 2;
    const has_label = s.flags.show_label && c.shows("label");
    const ls = c.label_px(Math.min((g.label_h_of_height ?? 0) * h, c.t.type.label_px[0] ?? 34));
    const st = live.state;
    if (st === "unavailable") {
        c.slash("unavailable_mark", cx, y + h / 2, Math.min(w, h) * 0.8);
        if (has_label) {
            c.label("label", 0, cx, y + (g.label_by ?? 0) * h, ch.label, ls, c.color("label"));
        }
        return;
    }
    const lb = g.level_bar;
    const bar_on = s.flags.show_level_bar;
    const th = Math.max(lb.min_thickness_px ?? 8, (lb.thickness_of_height ?? 0) * h);
    const bw = (lb.width_of_width ?? 0) * w;
    const by = y + (lb.cy ?? 0) * h;
    if (bar_on) {
        c.hbar("level_track", 0, cx - bw / 2, cx + bw / 2, by, th, c.color("level_track"));
    }
    if (st === "blocked") {
        return;
    }
    let warn = false;
    let text = "---";
    if (st === "value" && has(live.value)) {
        warn = live.warning;
        text = format_value(live.value, ch.decimals);
        if (bar_on) {
            const f = snap_fraction(c.t, fraction(ch.minimum, ch.maximum, live.value), bw);
            c.hbar("level_indicator", 0, cx - bw / 2, cx - bw / 2 + Math.max(th, bw * f), by, th, c.color("level_indicator", warn), cx - bw / 2, bw);
        }
    }
    const widest = Math.max(format_value(ch.maximum, ch.decimals).length, format_value(ch.minimum, ch.decimals).length);
    const by_height = (g.value_h_of_height ?? 0) * h;
    const by_width = w * (g.value_width_fill ?? 1) / (widest * (g.glyph_advance ?? 0.6));
    const vsz = c.value_px(Math.min(by_height, by_width) * c.palette.value_scale);
    if (s.flags.show_value) {
        c.value("value", 0, cx, y + (has_label ? g.value_cy ?? 0.5 : 0.5) * h, text, vsz, st === "no_data", warn);
    }
    if (has_label) {
        c.label("label", 0, cx, y + (g.label_by ?? 0) * h, ch.label, ls, c.color("label"));
    }
    if (c.shows("unit")) {
        c.label("unit", 0, cx, y + (g.unit_by ?? 0) * h + ls * 0.36, ch.unit_text, ls, c.color("unit"));
    }
    if (c.shows("secondary") && s.flags.show_peak && has(live.peak) && !bar_on) {
        c.label("secondary", 0, cx, y + (g.secondary_by ?? 0) * h, `PK ${format_value(live.peak, ch.decimals)}`, c.t.type.label_px[0] ?? 34, c.color("secondary"));
    }
    if (warn && s.band_on) {
        const m = Math.min(w, h);
        if (m < 380) {
            c.out.push({ type: "rect_border", part: "edge_band", instance: 0, color: c.color("edge_band"), x: x + 3, y: y + 3, w: w - 6, h: h - 6, radius: 10, stroke: 5 });
        } else {
            c.edge_band(cx, y + h / 2, m);
        }
    }
};

// --- bar ---------------------------------------------------------------------------------------

const paint_bar = (c: Ctx): void => {
    const s = c.s;
    const g = c.t.kinds.bar.geometry;
    const ch = s.spec[0]!;
    const live = s.live[0]!;
    const { x, y, w, h } = s;
    const rnd = round_ends(c.t);
    const st = live.state;
    // A value's fraction, rounded to whole blocks or ticks of a track `tl` long.
    const fr = (value: number, tl: number): number => snap_fraction(c.t, fraction(ch.minimum, ch.maximum, value), tl);
    let warn = false;
    let text = "---";
    if (st === "value" && has(live.value)) {
        warn = live.warning;
        text = format_value(live.value, ch.decimals);
    }
    const thin = g.track_thickness_px !== null;

    if (s.variant === 1) {
        const gv = g.vertical;
        const th = (gv.thickness_of_width ?? 0) * w;
        const tt = g.track_thickness_px ?? th;
        const bx = x + w / 2;
        const y0 = y + (gv.bar_bottom ?? 0) * h;
        const y1 = y + (gv.bar_top ?? 0) * h;
        const ls = c.label_px(0.3 * w);
        const vsz = c.value_px(0.5 * w);
        const ins = rnd ? th / 2 : 0;
        const tl = y0 - y1 - 2 * ins;
        const ys = (value: number): number => y0 - ins - fr(value, tl) * tl;
        if (st === "unavailable") {
            c.slash("unavailable_mark", bx, y + h / 2, w);
            c.label("label", 0, bx, y + (gv.label_by ?? 0) * h, ch.label, ls, c.color("label"));
            return;
        }
        c.seg("track", 0, bx, y0 - ins, bx, y1 + ins, c.color("track"), tt, bx, y0 - ins, tl);
        if (has(ch.warn_hi)) {
            c.seg("warning_band_hi", 0, bx, ys(ch.warn_hi), bx, y1 + ins, c.color("warning_band_hi"), tt, bx, y0 - ins, tl);
        }
        if (st === "blocked") {
            return;
        }
        if (st === "value" && has(live.value)) {
            const o = ys(origin_of(ch.minimum, ch.maximum, ch.origin));
            const e = ys(live.value);
            const [a, b] = o > e ? [o, e] : [e, o];
            c.seg("indicator", 0, bx, a, bx, b, c.color("indicator", warn), th, bx, y0 - ins, tl);
        }
        c.value("value", 0, bx, y + (gv.value_by ?? 0) * h - 6, text, vsz, st === "no_data", warn);
        c.label("label", 0, bx, y + (gv.label_by ?? 0) * h, ch.label, ls, c.color("label"));
        return;
    }

    const show_value = s.flags.show_value && c.shows("value");
    const show_label = s.flags.show_label && c.shows("label");
    const text_shown = s.flags.show_value || s.flags.show_label;
    const th = Math.min((g.thickness_of_height ?? 0) * h, g.max_thickness_px ?? 34);
    const tt = g.track_thickness_px ?? th;
    const by = y + (text_shown ? g.bar_cy ?? 0.74 : 0.5) * h;
    const ls = c.label_px((g.label_h_of_height ?? 0) * h);
    const vsz = c.value_px((g.value_h_of_height ?? 0) * h * c.palette.value_scale);
    const ty = y + (g.text_by ?? 0) * h;
    const ins = rnd ? th / 2 : 0;
    if (st === "unavailable") {
        c.slash("unavailable_mark", x + w / 2, y + h / 2, Math.min(w, h));
        if (show_label) {
            c.label("label", 0, x + ins, ty, ch.label, ls, c.color("label"), "start");
        }
        return;
    }
    const tl = w - 2 * ins;
    const xs = (value: number): number => x + ins + fr(value, tl) * tl;
    c.seg("track", 0, x + ins, by, x + w - ins, by, c.color("track"), tt, x + ins, by, tl);
    if (has(ch.warn_hi)) {
        c.seg("warning_band_hi", 0, xs(ch.warn_hi), by, x + w - ins, by, c.color("warning_band_hi"), tt, x + ins, by, tl);
    }
    if (has(ch.warn_lo)) {
        c.seg("warning_band_lo", 0, x + ins, by, xs(ch.warn_lo), by, c.color("warning_band_lo"), tt, x + ins, by, tl);
    }
    if (st === "blocked") {
        return;
    }
    if (st === "value" && has(live.value)) {
        const o = xs(origin_of(ch.minimum, ch.maximum, ch.origin));
        const e = xs(live.value);
        const [a, b] = o < e ? [o, e] : [e, o];
        if (b - a > 0.3) {
            c.t.kinds.dial.geometry.glow_layers.forEach((layer, index) => {
                const name = layer.part ?? "glow_outer";
                c.line(name as Part, index, a, by, b, by, c.glow_color(name, warn ? "warning" : "accent"), th + 2 * (layer.width_add_ratio ?? 0) * REF_PX, "round");
            });
        }
        c.seg("indicator", 0, a, by, b, by, c.color("indicator", warn), th, x + ins, by, tl);
        if (live.beyond !== "inside") {
            const above = live.beyond === "above";
            const ex = above ? x + w + 4 : x - 4;
            const d = above ? 12 : -12;
            c.polygon("over_range_chevron", 0, [[ex + d, by], [ex, by - 10], [ex, by + 10]], c.color("over_range_chevron"));
        }
        if (thin) {
            const px = xs(live.value);
            c.polygon("pointer", 0, [[px, by - th / 2 - 3], [px - 9, by - th / 2 - 19], [px + 9, by - th / 2 - 19]], c.color("pointer"));
        }
    }
    const og = origin_of(ch.minimum, ch.maximum, ch.origin);
    if (og > ch.minimum) {
        const m = g.origin_mark;
        c.line("origin_mark", 0, xs(og), by - th / 2 - (m.overshoot_px ?? 8), xs(og), by + th / 2 + (m.overshoot_px ?? 8), c.color("origin_mark"), m.width_px ?? 5, "butt");
    }
    if (has(ch.target)) {
        const tx = xs(ch.target);
        const t0 = by + th / 2 + 5;
        const hh = Math.max(12, th * (g.target_marker.height_of_thickness ?? 0.6));
        c.polygon("target_marker", 0, [[tx, t0], [tx - hh * 0.6, t0 + hh], [tx + hh * 0.6, t0 + hh]], c.color("target_marker"));
    }
    if (show_label) {
        c.label("label", 0, x + ins, ty, ch.label, ls, c.color("label"), "start");
    }
    if (show_value) {
        c.value("value", 0, x + w - ins, ty - vsz * c.t.type.baseline_of_size, text, vsz, st === "no_data", warn, "end");
    }
};

// --- lamp --------------------------------------------------------------------------------------

const paint_lamp = (c: Ctx): void => {
    const s = c.s;
    const g = c.t.kinds.lamp.geometry;
    const ch = s.spec[0]!;
    const live = s.live[0]!;
    const { x, y, w, h } = s;
    const r = (g.disc_r_of_height ?? 0.32) * h;
    const show_label = s.flags.show_label && c.shows("label");
    const dx = show_label ? x + (g.disc_cx_of_height ?? 0.5) * h : x + w / 2;
    const dy = y + h / 2;
    const ls = c.label_px((g.label_h_of_height ?? 0.3) * h);
    const st = live.state;
    const on = st === "value" && live.value !== null && live.value !== 0;
    if (st === "unavailable") {
        c.line("unavailable_mark", 0, dx - r, dy + r, dx + r, dy - r, c.color("unavailable_mark"), 4, "round");
    } else if (st === "blocked") {
        c.arc("disc", 0, dx, dy, r - 1.5, 3, 0, 360, c.color("disc", false, false, false, true), "butt");
        return;
    } else if (st === "no_data") {
        c.arc("disc", 0, dx, dy, r - 1.5, 3, 0, 360, c.color("disc", false, true), "butt");
        c.line("no_data_mark", 0, dx - r * 0.45, dy, dx + r * 0.45, dy, c.color("no_data_mark"), 4, "round");
    } else {
        c.disc("disc", 1, dx, dy, r, c.color("disc", false, false, !on));
    }
    if (show_label) {
        c.label("label", 0, x + (g.label_x_of_height ?? 0.98) * h, dy + ls * 0.36, ch.label, ls, c.color("label", false, false, !on), "start");
    }
};

// --- dual --------------------------------------------------------------------------------------

const paint_dual = (c: Ctx): void => {
    const s = c.s;
    const g = c.t.kinds.dual.geometry;
    const { s: S, cx, cy, top } = radial_frame(s.x, s.y, s.w, s.h);
    const tw = (g.track_width_ratio ?? 0) * S;
    const iw = (g.indicator_width_ratio ?? 0) * S;
    const wm = Math.max(tw, iw);
    const r1 = S / 2 - (g.inset_ratio ?? 0) * S - wm / 2;
    const r2 = r1 - wm - (g.gap_ratio ?? 0) * S;
    const a0 = 135;
    const a1 = 405;
    const ang = (f: number): number => a0 + f * (a1 - a0);
    const states = s.live.map((live) => live.state);
    const all_unavailable = states.every((state) => state === "unavailable");
    const any_missing = states.some((state) => state === "blocked" || state === "unavailable");
    if (all_unavailable) {
        c.slash("unavailable_mark", cx, cy, S);
    }
    const vsz = c.value_px((g.value_h_ratio ?? 0) * S * c.palette.value_scale);
    const ls = c.label_px((g.label_h_ratio ?? 0) * S);
    let any_warn = false;
    for (let i = 0; i < 2 && i < s.spec.length; i++) {
        const ch = s.spec[i]!;
        const live = s.live[i]!;
        const outer = i === 0;
        const r = outer ? r1 : r2;
        const role = outer ? "accent" : "accent2";
        const fr = (value: number): number => fraction(ch.minimum, ch.maximum, value);
        // Each ring counts its own segments or ticks, from its own length.
        const step = arc_step(c.t, r, a1 - a0);
        const snap = (a: number): number => snap_angle(a, a0, step);
        const st = live.state;
        if (st !== "unavailable") {
            const track: Part = outer ? "outer_track" : "inner_track";
            const band: Part = outer ? "outer_warning_band" : "inner_warning_band";
            c.ring(track, 0, cx, cy, r, a0, a1, c.color(track), tw, a0, step);
            if (has(ch.warn_hi)) {
                c.ring(band, 0, cx, cy, r, snap(ang(fr(ch.warn_hi))), a1, c.color(band), tw, a0, step);
            }
            if (has(ch.warn_lo)) {
                c.ring(band, 1, cx, cy, r, a0, snap(ang(fr(ch.warn_lo))), c.color(band), tw, a0, step);
            }
        }
        if (st === "blocked") {
            continue;
        }
        let warn = false;
        let text = "---";
        const ind: Part = outer ? "outer_indicator" : "inner_indicator";
        if (st === "value" && has(live.value)) {
            warn = live.warning;
            any_warn = any_warn || warn;
            text = format_value(live.value, ch.decimals);
            const o = snap(ang(fr(origin_of(ch.minimum, ch.maximum, ch.origin))));
            const e = snap(ang(fr(live.value)));
            const [fa, fb] = o < e ? [o, e] : [e, o];
            c.glow_arcs(outer ? "outer_glow" : "inner_glow", cx, cy, r, fa, fb, iw, warn ? "warning" : role, S);
            if (fb - fa > 0.3) {
                c.ring(ind, 0, cx, cy, r, fa, fb, c.color(ind, warn), iw, a0, step);
            } else if (step === null) {
                const [ix, iy] = polar(cx, cy, r, fa);
                c.disc(ind, 1, ix, iy, iw / 2, c.color(ind, warn));
            }
        }
        const vy = top + (outer ? g.value0_cy ?? 0 : g.value1_cy ?? 0) * S;
        const ly = top + (outer ? g.label0_cy ?? 0 : g.label1_cy ?? 0) * S;
        if (st === "unavailable") {
            if (!all_unavailable) {
                const mark: Part = outer ? "outer_unavailable_mark" : "inner_unavailable_mark";
                c.line(mark, 0, cx - 0.07 * S, vy + 0.035 * S, cx + 0.07 * S, vy - 0.035 * S, c.color(mark), 5, "round");
            }
        } else if (s.flags.show_value) {
            c.value(outer ? "outer_value" : "inner_value", 0, cx, vy, text, vsz, st === "no_data", warn);
        }
        if (s.flags.show_label && c.shows("label")) {
            // gen.py places the dot from an estimate of the label's width, and so does this.
            const estimate = ch.label.length * ls * 0.68;
            const dot_r = (g.dot_r_ratio ?? 0) * S;
            const lx = cx - (estimate + 3 * dot_r) / 2;
            const dot: Part = outer ? "outer_dot" : "inner_dot";
            const label: Part = outer ? "outer_label" : "inner_label";
            c.disc(dot, 0, lx + dot_r, ly, dot_r, c.color(dot));
            c.label(label, 0, lx + 3 * dot_r, ly + ls * 0.36, ch.label, ls, c.color(label), "start");
        }
    }
    if (!any_missing && s.flags.show_value) {
        const dy = top + (g.divider_cy ?? 0) * S;
        c.line("divider", 0, cx - 0.16 * S, dy, cx + 0.16 * S, dy, c.color("divider"), 2.5, "butt");
    }
    if (any_warn) {
        c.edge_band(cx, cy, S);
    }
};

// --- columns -----------------------------------------------------------------------------------

const paint_columns = (c: Ctx): void => {
    const s = c.s;
    const g = c.t.kinds.columns.geometry;
    const { x, y, w, h } = s;
    const count = s.spec.length;
    if (count === 0) {
        return;
    }
    const ch0 = s.spec[0]!;
    const ax0 = x + (g.area.x0 ?? 0) * w;
    const ax1 = x + (g.area.x1 ?? 1) * w;
    const ay0 = y + (g.area.y0 ?? 0) * h;
    const ay1 = y + (g.area.y1 ?? 1) * h;
    const pitch = (ax1 - ax0) / count;
    const cw = pitch * (g.column_fill_of_pitch ?? 0.68);
    const track_w = g.track_width_px ?? cw;
    const ls = c.label_px(0.062 * Math.min(w, h));
    const ins = round_ends(c.t) ? cw / 2 : 0;
    const tl = ay1 - ay0 - 2 * ins;
    const states = s.live.map((live) => live.state);
    if (states.every((state) => state === "unavailable")) {
        c.slash("unavailable_mark", x + w / 2, y + h / 2, Math.min(w, h));
        c.label("label", 0, x + w / 2, y + (g.header_by ?? 0) * h, ch0.label, ls, c.color("label"));
        return;
    }
    let hi = -1;
    let hi_value = 0;
    let lo_value = 0;
    let live_count = 0;
    s.live.forEach((live, index) => {
        if (live.state !== "value" || !has(live.value)) {
            return;
        }
        if (live_count === 0 || live.value > hi_value) {
            hi_value = live.value;
            hi = index;
        }
        if (live_count === 0 || live.value < lo_value) {
            lo_value = live.value;
        }
        live_count++;
    });
    let any_warn = false;
    s.live.forEach((live, i) => {
        const cxm = ax0 + pitch * (i + 0.5);
        if (live.state !== "unavailable") {
            c.seg("col_track", i, cxm, ay1 - ins, cxm, ay0 + ins, c.color("col_track"), track_w, cxm, ay1 - ins, tl);
        } else {
            c.line("col_unavailable_mark", i, cxm - cw * 0.4, ay1 - 0.06 * h, cxm + cw * 0.4, ay1 - 0.06 * h - cw * 0.8, c.color("col_unavailable_mark"), 4, "round");
        }
        if (live.state === "blocked") {
            return;
        }
        if (live.state === "value" && has(live.value)) {
            any_warn = any_warn || live.warning;
            const top = ay1 - ins - snap_fraction(c.t, fraction(ch0.minimum, ch0.maximum, live.value), tl) * tl;
            c.seg("col_indicator", i, cxm, ay1 - ins, cxm, top, c.color("col_indicator", live.warning), cw, cxm, ay1 - ins, tl);
            if (i === hi) {
                const t0 = ay0 - 6;
                const mh = (g.marker.height_ratio ?? 0) * h;
                const mw = (g.marker.half_width_ratio ?? 0) * w;
                c.polygon("highest_marker", 0, [[cxm, t0], [cxm - mw, t0 - mh], [cxm + mw, t0 - mh]], c.color("highest_marker"));
            }
        }
        if (c.shows("numbers")) {
            c.label("col_number", i, cxm, y + (g.numbers_by ?? 0) * h + ls * 0.36, live.state === "value" ? String(i + 1) : "-", ls, c.color("col_number", false, false, i !== hi));
        }
    });
    const dash: Dash = { on: 8, off: 7, offset: 0 };
    if (has(ch0.warn_hi) && ch0.maximum > ch0.minimum) {
        const yw = ay1 - ins - fraction(ch0.minimum, ch0.maximum, ch0.warn_hi) * tl;
        c.line("warning_line_hi", 0, ax0, yw, ax1, yw, c.color("warning_line_hi"), 3, "butt", dash);
    }
    if (has(ch0.warn_lo) && ch0.maximum > ch0.minimum) {
        const yw = ay1 - ins - fraction(ch0.minimum, ch0.maximum, ch0.warn_lo) * tl;
        c.line("warning_line_lo", 0, ax0, yw, ax1, yw, c.color("warning_line_lo"), 3, "butt", dash);
    }
    if (states.every((state) => state === "blocked")) {
        return;
    }
    const vsz = c.value_px((g.value_h_of_height ?? 0) * h * c.palette.value_scale);
    if (s.flags.show_label && c.shows("label")) {
        c.label("label", 0, x + (g.label_x ?? 0) * w, y + (g.header_by ?? 0) * h, ch0.label, ls, c.color("label"), "start");
    }
    if (s.flags.show_value) {
        const text = hi >= 0 ? format_value(hi_value, ch0.decimals) : "---";
        c.value("value", 0, x + (g.value_x ?? 1) * w, y + (g.header_by ?? 0) * h - vsz * c.t.type.baseline_of_size, text, vsz, hi < 0, hi >= 0 && s.live[hi]!.warning, "end");
    }
    if (live_count > 1 && c.shows("secondary")) {
        c.label("secondary", 0, x + w / 2, y + (g.secondary_by ?? 0) * h + ls * 0.36, `SPREAD ${format_value(hi_value - lo_value, ch0.decimals)}`, ls, c.color("secondary"));
    }
    if (any_warn) {
        c.edge_band(x + w / 2, y + h / 2, Math.min(w, h));
    }
};

// --- gforce ------------------------------------------------------------------------------------

const paint_gforce = (c: Ctx): void => {
    const s = c.s;
    const g = c.t.kinds.gforce.geometry;
    const { s: S, cx, top } = radial_frame(s.x, s.y, s.w, s.h);
    const cy = top + (g.cy_ratio ?? 0.44) * S;
    const k = (g.g_radius_ratio ?? 0) * S;
    const vsz = c.value_px((g.value_h_ratio ?? 0) * S * c.palette.value_scale);
    const vy = top + (g.value_cy ?? 0) * S;
    const st = s.state;
    if (st === "unavailable") {
        c.slash("unavailable_mark", cx, cy, S);
        return;
    }
    const rings = g.rings_g.filter(has);
    rings.forEach((ring, index) => {
        c.arc("ring", index, cx, cy, ring * k, g.ring_width_px ?? 3.5, 0, 360, c.color("ring"), "butt");
    });
    const lim = rings[rings.length - 1] ?? 1.5;
    const rm = lim * k;
    c.line("cross_h", 0, cx - rm, cy, cx + rm, cy, c.color("cross_h"), 2.5, "butt");
    c.line("cross_v", 0, cx, cy - rm, cx, cy + rm, c.color("cross_v"), 2.5, "butt");
    if (st === "blocked") {
        return;
    }
    if (s.flags.show_peak && c.shows("peak_envelope") && s.envelope !== null && s.envelope.some((e) => e > 0)) {
        const points = s.envelope.map((e, d): [number, number] => {
            const r = Math.min(e, lim);
            const a = d * (360 / s.envelope!.length) * Math.PI / 180;
            return [cx + r * k * Math.sin(a), cy - r * k * Math.cos(a)];
        });
        const e = g.envelope;
        c.path("peak_envelope", 0, points, c.color("peak_envelope"), {
            w: e.width_px ?? 3.5, join: "round", closed: true, dash: { on: e.dash_px[0] ?? 8, off: e.dash_px[1] ?? 7, offset: 0 }
        });
    }
    if (c.shows("ring_label")) {
        c.label("ring_label", 0, cx + 10, cy - k + 28, "1g", GFORCE_RING_LABEL_PX, c.color("ring_label"), "start");
    }
    let text = "---";
    const vx = s.live[0]?.value ?? null;
    const vyv = s.live[1]?.value ?? null;
    if (st === "value" && has(vx) && has(vyv)) {
        const mag = Math.hypot(vx, vyv);
        text = format_value(mag, 2);
        const map = (a: number, b: number): [number, number] => {
            const m = Math.hypot(a, b);
            const sc = m > 0 ? Math.min(1, lim / m) : 1;
            return [cx + a * k * sc, cy - b * k * sc];
        };
        const points = s.trail.map((point) => map(point.x, point.y));
        const [dx, dy] = map(vx, vyv);
        const last = points[points.length - 1];
        if (last === undefined || Math.hypot(last[0] - dx, last[1] - dy) > 0.01) {
            points.push([dx, dy]);
        }
        const t = g.trail;
        const min_w = t.width_min_px ?? 4;
        const max_w = t.width_max_px ?? 11;
        for (let i = 0; i + 1 < points.length; i++) {
            const wd = min_w + (max_w - min_w) * i / Math.max(1, points.length - 2);
            c.line("trail", i, points[i]![0], points[i]![1], points[i + 1]![0], points[i + 1]![1], c.color("trail"), wd, "round");
        }
        c.disc("dot", 0, dx, dy, (g.dot_r_ratio ?? 0) * S, c.color("dot"));
        c.arc("halo", 0, dx, dy, (g.halo_r_ratio ?? 0) * S, 2.5, 0, 360, c.color("halo"), "butt");
        if (mag > lim) {
            c.tri("over_range_chevron", 0, cx, cy, Math.atan2(-vyv, vx) * 180 / Math.PI, rm + 0.06 * S, rm + 0.02 * S, 0.03 * S, c.color("over_range_chevron"));
        }
    }
    if (s.flags.show_value) {
        const baseline = vy + vsz * c.t.type.baseline_of_size;
        c.out.push({ type: "text", part: "value", instance: 0, color: c.color("value", false, st === "no_data"), x: cx - 8, y: baseline, anchor: "middle", face: "value", size: vsz, text });
        if (st === "value") {
            const unit = s.spec[0]?.unit_text || "g";
            c.label("unit", 0, cx - 8 + text.length * vsz * 0.31 + 6, baseline, unit, GFORCE_UNIT_PX, c.color("unit"), "start");
        }
    }
};

// --- strip -------------------------------------------------------------------------------------

/** The unbroken runs of a series of points, a null y a gap. */
const runs_of = (points: readonly (readonly [number, number | null])[]): [number, number][][] => {
    const runs: [number, number][][] = [];
    let current: [number, number][] = [];
    for (const [px, py] of points) {
        if (py === null) {
            if (current.length > 0) {
                runs.push(current);
            }
            current = [];
        } else {
            current.push([px, py]);
        }
    }
    if (current.length > 0) {
        runs.push(current);
    }
    return runs;
};

const paint_strip = (c: Ctx): void => {
    const s = c.s;
    const g = c.t.kinds.strip.geometry;
    const ch = s.spec[0]!;
    const live = s.live[0]!;
    const { x, y, w, h } = s;
    const cx = x + w / 2;
    const m = Math.min(w, h);
    const px0 = x + (g.plot.x0 ?? 0) * w;
    const px1 = x + (g.plot.x1 ?? 1) * w;
    const py0 = y + (g.plot.y0 ?? 0) * h;
    const py1 = y + (g.plot.y1 ?? 1) * h;
    const ls = c.label_px(0.062 * m);
    const vsz = c.value_px((g.value_h_of_height ?? 0) * h * c.palette.value_scale);
    const sy = (value: number): number => py1 - fraction(ch.minimum, ch.maximum, value) * (py1 - py0);
    const st = live.state;
    if (st === "unavailable") {
        c.slash("unavailable_mark", cx, y + h / 2, m);
        c.label("label", 0, cx, y + (g.label_by ?? 0) * h, ch.label, ls, c.color("label"));
        return;
    }
    const og = origin_of(ch.minimum, ch.maximum, ch.origin, false);
    const lw = Math.max(3, (g.line_width_ratio ?? 0) * m);
    const samples = s.strip;
    const n = samples.length;
    let newest = -1;
    let peak = -1;
    samples.forEach((sample, i) => {
        if (has(sample)) {
            newest = i;
            if (peak < 0 || sample > (samples[peak] as number)) {
                peak = i;
            }
        }
    });
    const sx = (i: number): number => px0 + (px1 - px0) * i / (n > 1 ? n - 1 : 1);
    if (st !== "blocked" && newest >= 0) {
        const points = samples.map((sample, i): [number, number | null] => [sx(i), has(sample) ? sy(sample) : null]);
        const mode = g.plot_mode;
        if (mode === "bars") {
            const bw = (px1 - px0) / (g.samples ?? 60) * 2;
            // Every third sample, counted back from the newest, so the newest is always a bar.
            for (let i = (n - 1) % 3; i < n; i += 3) {
                const sample = samples[i];
                if (!has(sample ?? null)) {
                    continue;
                }
                const top = Math.min(sy(sample!), sy(og));
                c.rect("plot_bars", i, sx(i) - bw / 2, top, bw, Math.max(3, Math.abs(sy(og) - sy(sample!))), c.color("plot_bars"));
            }
        } else {
            const runs = runs_of(points);
            if (mode === "fill") {
                runs.forEach((run, index) => c.path("plot_fill", index, run, c.color("plot_fill"), { mode: "fill", base_y: sy(og) }));
            }
            runs.forEach((run, index) => {
                // The stepped plot holds each third sample until the next, as gen.py draws it.
                const drawn = mode === "steps" ? stepped(run) : run;
                c.path("plot_line", index, drawn, c.color("plot_line"), { w: lw, cap: "round", join: "round" });
            });
        }
        if (st === "value" && newest === n - 1) {
            c.disc("end_dot", 0, sx(newest), sy(samples[newest] as number), (g.end_dot_r_ratio ?? 0) * m, c.color("end_dot", live.warning));
        }
        if (s.flags.show_peak && peak >= 0) {
            const px = sx(peak);
            const pyv = sy(samples[peak] as number);
            c.polygon("peak_marker", 0, [[px, pyv - 9], [px - 12, pyv - 29], [px + 12, pyv - 29]], c.color("peak_marker"));
        }
    }
    const span = ch.maximum - ch.minimum;
    [1 / 3, 2 / 3, 1].forEach((q, i) => {
        const gv = ch.minimum + span * q;
        if (Math.abs(gv - og) > 1e-6) {
            c.line("grid", i, px0, sy(gv), px1, sy(gv), c.color("grid"), 2.5, "butt", { on: 4, off: 7, offset: 0 });
        }
    });
    if (has(ch.warn_hi)) {
        c.line("warning_line", 0, px0, sy(ch.warn_hi), px1, sy(ch.warn_hi), c.color("warning_line"), 3, "butt", { on: 8, off: 7, offset: 0 });
    }
    c.line("origin_line", 0, px0, sy(og), px1, sy(og), c.color("origin_line"), 2.5, "butt");
    if (st === "blocked") {
        return;
    }
    const warn = st === "value" && live.warning;
    const text = st === "value" && has(live.value) ? format_value(live.value, ch.decimals) : "---";
    if (s.flags.show_label && c.shows("label")) {
        c.label("label", 0, cx, y + (g.label_by ?? 0) * h, ch.label, ls, c.color("label"));
    }
    if (s.flags.show_value) {
        c.value("value", 0, cx, y + (g.value_cy ?? 0) * h, text, vsz, st === "no_data", warn);
    }
    if (s.flags.show_peak && peak >= 0 && c.shows("secondary")) {
        const held = has(live.peak) ? live.peak : samples[peak] as number;
        c.label("secondary", 0, cx, y + (g.secondary_by ?? 0) * h + 12, `PK ${format_value(held, ch.decimals)}`, c.t.type.label_px[0] ?? 34, c.color("secondary"));
    }
    if (warn) {
        c.edge_band(cx, y + h / 2, m);
    }
};

/** A run held flat from each third point to the next, then stepped: gen.py's `H x V y`. The
 * thirds are counted back from the run's newest point, so the line always reaches it. */
const stepped = (run: readonly [number, number][]): [number, number][] => {
    const first = run[0];
    if (first === undefined) {
        return [];
    }
    const out: [number, number][] = [first];
    let y = first[1];
    for (let i = (run.length - 1) % 3 || 3; i < run.length; i += 3) {
        const [px, py] = run[i]!;
        out.push([px, y], [px, py]);
        y = py;
    }
    return out;
};

// --- xy ----------------------------------------------------------------------------------------

const paint_xy = (c: Ctx): void => {
    const s = c.s;
    const g = c.t.kinds.xy.geometry;
    const chx = s.spec[0]!;
    const chy = s.spec[1] ?? chx;
    const { x, y, w, h } = s;
    const cx = x + w / 2;
    const m = Math.min(w, h);
    const px0 = x + (g.plot.x0 ?? 0) * w;
    const px1 = x + (g.plot.x1 ?? 1) * w;
    const py0 = y + (g.plot.y0 ?? 0) * h;
    const py1 = y + (g.plot.y1 ?? 1) * h;
    const ls = c.label_px(0.062 * m);
    const vsz = c.value_px((g.value_h_of_height ?? 0) * h * c.palette.value_scale);
    const sx = (value: number): number => px0 + fraction(chx.minimum, chx.maximum, value) * (px1 - px0);
    const sy = (value: number): number => py1 - fraction(chy.minimum, chy.maximum, value) * (py1 - py0);
    const st = s.state;
    if (st === "unavailable") {
        c.slash("unavailable_mark", cx, y + h / 2, m);
        c.label("label", 0, cx, y + (g.label_by ?? 0) * h, chy.label, ls, c.color("label"));
        return;
    }
    c.path("axes", 0, [[px0, py0], [px0, py1], [px1, py1]], c.color("axes"), { w: 2.5 });
    if (st === "blocked") {
        return;
    }
    if (s.reference.length > 1) {
        c.path("reference_run", 0, s.reference.map((point) => [sx(point.x), sy(point.y)]), c.color("reference_run"), {
            w: g.reference_width_px ?? 4, dash: { on: g.reference_dash_px[0] ?? 9, off: g.reference_dash_px[1] ?? 8, offset: 0 }
        });
    }
    let warn = false;
    let text = "---";
    const vx = s.live[0]?.value ?? null;
    const vyv = s.live[1]?.value ?? null;
    if (st === "value" && has(vx) && has(vyv)) {
        warn = s.live[1]?.warning ?? false;
        text = format_value(vyv, chy.decimals);
        if (s.trace !== null) {
            // The filled bins in x order, the current point in its place, a gap at an empty bin;
            // the current point's own bin is the current point (the firmware's xy trace).
            const own = xy_bin_of(chx, vx);
            const points: [number, number | null][] = [];
            let placed = false;
            for (let bin = 0; bin < XY_BINS; bin++) {
                const bx = xy_bin_x(chx.minimum, chx.maximum, bin);
                if (!placed && vx <= bx) {
                    points.push([sx(vx), sy(vyv)]);
                    placed = true;
                }
                if (bin === own) {
                    continue;
                }
                const value = s.trace[bin] ?? null;
                points.push([sx(bx), has(value) ? sy(value) : null]);
            }
            if (!placed) {
                points.push([sx(vx), sy(vyv)]);
            }
            runs_of(points).forEach((run, index) => {
                c.path("live_trace", index, run, c.color("live_trace"), { w: Math.max(3, (g.line_width_ratio ?? 0) * m), cap: "round", join: "round" });
            });
        }
        c.disc("dot", 0, sx(vx), sy(vyv), (g.dot_r_ratio ?? 0) * m, c.color("dot", warn));
    }
    if (s.flags.show_label && c.shows("label")) {
        c.label("label", 0, cx, y + (g.label_by ?? 0) * h, chy.label, ls, c.color("label"));
    }
    if (s.flags.show_value) {
        c.value("value", 0, cx, y + (g.value_cy ?? 0) * h, text, vsz, st === "no_data", warn);
    }
    if (c.shows("axis_labels")) {
        c.label("axis_min", 0, px0, y + (g.axis_labels_by ?? 0) * h, format_value(chx.minimum, chx.decimals), XY_AXIS_LABEL_PX, c.color("axis_min"), "start");
        c.label("axis_max", 0, px1, y + (g.axis_labels_by ?? 0) * h, format_value(chx.maximum, chx.decimals), XY_AXIS_LABEL_PX, c.color("axis_max"), "end");
    }
    if (warn) {
        c.edge_band(cx, y + h / 2, m);
    }
};

/** gauge_ui's `XyTrace::bin_of`: the bin a reading falls in, or XY_BINS for none. */
export const xy_bin_of = (x_channel: ChannelSpec, value: number): number => {
    if (!Number.isFinite(value) || value < x_channel.minimum || value > x_channel.maximum || !(x_channel.maximum > x_channel.minimum)) {
        return XY_BINS;
    }
    const position = (value - x_channel.minimum) / (x_channel.maximum - x_channel.minimum) * (XY_BINS - 1);
    return Math.min(XY_BINS - 1, Math.floor(position + 0.5));
};

// --- the entry points --------------------------------------------------------------------------

const PAINTERS: Readonly<Record<WidgetScene["kind"], (c: Ctx) => void>> = {
    dial: paint_dial,
    number: paint_number,
    bar: paint_bar,
    lamp: paint_lamp,
    dual: paint_dual,
    columns: paint_columns,
    gforce: paint_gforce,
    strip: paint_strip,
    xy: paint_xy
};

/** The rank of a part in the kind's draw order; parts it does not list go last. */
export const draw_rank = (k: KindTables<unknown>, part: Part): number => {
    const index = k.draw_order.findIndex((step) => step.part === part);
    return index < 0 ? Number.MAX_SAFE_INTEGER : index;
};

/** A widget's primitives, in its kind's draw order (the painter's order within a part). */
export const paint = (scene: WidgetScene): Prim[] => {
    const c = new Ctx(scene);
    PAINTERS[scene.kind](c);
    const ranked = c.out.map((prim, index) => ({ prim, index, rank: draw_rank(c.k, prim.part) }));
    ranked.sort((left, right) => left.rank - right.rank || left.index - right.index);
    return ranked.map((entry) => entry.prim);
};

/** The overlays, in panel pixels: the degraded badge, drawn last on any layout, and the built-in
 * layout's notice above it. */
export const paint_overlays = (tables: StyleTables, palette: ScenePalette, which: { badge: boolean; notice: boolean }): Prim[] => {
    const out: Prim[] = [];
    if (which.notice) {
        const n = tables.built_in_notice;
        out.push({ type: "text", part: "label", instance: 202, color: palette.roles[n.color], x: n.cx, y: n.baseline_y, anchor: "middle", face: "label", size: n.font_px, text: n.text });
    }
    if (which.badge) {
        const b = tables.degraded_badge;
        out.push({ type: "disc", part: "value", instance: 200, color: palette.roles[b.fill], cx: b.cx, cy: b.cy, r: b.r });
        out.push({ type: "text", part: "value", instance: 201, color: palette.roles[b.mark_role], x: b.cx, y: b.cy + b.mark_font_px * 0.36, anchor: "middle", face: "label", size: b.mark_font_px, text: b.mark });
    }
    return out;
};
