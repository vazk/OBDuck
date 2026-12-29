#include "painter.hpp"

#include "obduck/gauge_render/fonts.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace obduck {
namespace gauge_render {

using gauge_styles::KindTables;
using gauge_styles::Role;
using gauge_styles::StyleTables;
using gauge_ui::ScaleEnd;
using gauge_ui::WidgetKind;
using gauge_ui::WidgetState;

namespace {

constexpr float PI_F = 3.14159265358979f;
// The value font a widget falls back to when its palette's face is not in this image: the
// first style's first palette's (rounded_ring, activity_rings).
constexpr uint8_t FALLBACK_VALUE_FONT = 1;
// gen.py draws these at fixed sizes, not from a step.
constexpr uint16_t GFORCE_RING_LABEL_PX = 24;
constexpr uint16_t GFORCE_UNIT_PX = 28;
constexpr uint16_t XY_AXIS_LABEL_PX = 24;
constexpr uint16_t SYSTEM_NOTICE_PX = 14;
constexpr uint16_t NEEDLE_UNIT_PX = 24;
constexpr float SYSTEM_NOTICE_BASELINE = 362.0f;
// gen.py's REF: the bar's glow is widened by a ratio of the panel, not of the bar.
constexpr float REF_PX = 466.0f;
// fine_line's pointer over a thin bar's value: gen.py's fixed pixel sizes.
constexpr float POINTER_GAP_PX = 3.0f;
constexpr float POINTER_HEIGHT_PX = 16.0f;
constexpr float POINTER_HALF_WIDTH_PX = 9.0f;

float clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

float deg(float a) {
    return a * PI_F / 180.0f;
}

void pt(float cx, float cy, float r, float a, float& x, float& y) {
    x = cx + r * std::cos(deg(a));
    y = cy + r * std::sin(deg(a));
}

void fmt(char* out, std::size_t size, float value, uint8_t decimals) {
    std::snprintf(out, size, "%.*f", static_cast<int>(decimals), static_cast<double>(value));
}

const KindTables& kind_tables(const StyleTables& t, WidgetKind kind) {
    switch (kind) {
        case WidgetKind::DIAL: return t.dial;
        case WidgetKind::NUMBER: return t.number;
        case WidgetKind::BAR: return t.bar;
        case WidgetKind::LAMP: return t.lamp;
        case WidgetKind::DUAL: return t.dual;
        case WidgetKind::COLUMNS: return t.columns;
        case WidgetKind::GFORCE: return t.gforce;
        case WidgetKind::STRIP: return t.strip;
        case WidgetKind::XY: return t.xy;
    }
    return t.number;
}

float origin_of(const ChannelSpec& ch, bool allow) {
    if (allow && ch.has_origin) {
        return ch.origin;
    }
    return (ch.minimum < 0.0f && 0.0f < ch.maximum) ? 0.0f : ch.minimum;
}

float fraction(const ChannelSpec& ch, float v) {
    const float span = ch.maximum - ch.minimum;
    return span > 0.0f ? clamp01((v - ch.minimum) / span) : 0.0f;
}

class Ctx {
public:
    Ctx(const WidgetScene& scene, PrimList& out)
        : s(scene), t(*scene.tables), k(kind_tables(*scene.tables, scene.kind)), out(out),
          show(shown_parts(scene)) {
    }

    const WidgetScene& s;
    const StyleTables& t;
    const KindTables& k;
    PrimList& out;
    uint32_t show;

    bool flag(uint8_t bit) const {
        return (s.flags & bit) != 0;
    }
    bool shows(uint32_t bit) const {
        return (show & bit) != 0;
    }
    bool round_caps() const {
        // The style's caps on arcs and straight ends (gen.py's ST['caps']). EndCaps is per kind
        // geometry for dial, bar and dual, and every style gives the three kinds the same.
        return t.dial_geometry.end_caps == gauge_styles::EndCaps::ROUND;
    }
    bool round_ends() const {
        // Whether a bar or a column is inset by its caps: round caps, in the fill mode only
        // (gen.py's rnd).
        return round_caps() && t.dial_geometry.indicator_mode == gauge_styles::IndicatorMode::FILL;
    }

    uint32_t role(Role r) const {
        return s.palette.roles[static_cast<uint8_t>(r)];
    }

    uint32_t source(const gauge_styles::ColorSource& src) const {
        switch (src.kind) {
            case gauge_styles::SourceKind::ROLE:
                return s.palette.roles[src.index % gauge_styles::ROLE_COUNT];
            case gauge_styles::SourceKind::BLEND:
                return s.palette.blends[src.index % gauge_styles::BLEND_COUNT];
            case gauge_styles::SourceKind::GLOW:
            case gauge_styles::SourceKind::NONE:
                break;
        }
        return role(Role::FOREGROUND);
    }

    // The part's colour by the kind's draw order: its base, or what replaces it.
    uint32_t color(Part part, bool warn = false, bool no_data = false, bool alternate = false,
                   bool blocked = false) const {
        for (uint8_t i = 0; i < k.draw_order_count; i++) {
            const gauge_styles::DrawStep& step = k.draw_order[i];
            if (step.part != part) {
                continue;
            }
            const gauge_styles::ColorRule& rule = step.color;
            if (blocked && rule.blocked.kind != gauge_styles::SourceKind::NONE) {
                return source(rule.blocked);
            }
            if (no_data && rule.no_data.kind != gauge_styles::SourceKind::NONE) {
                return source(rule.no_data);
            }
            if (warn && rule.warning.kind != gauge_styles::SourceKind::NONE) {
                return source(rule.warning);
            }
            if (alternate && rule.alternate.kind != gauge_styles::SourceKind::NONE) {
                return source(rule.alternate);
            }
            return source(rule.base);
        }
        return role(Role::FOREGROUND);
    }

    uint16_t value_px(float target) const {
        return pick_step(t.type.value_px, t.type.value_count, target);
    }
    uint16_t label_px(float target) const {
        return pick_step(t.type.label_px, t.type.label_count, target);
    }
    const lv_font_t* value_font(uint16_t px) const {
        const lv_font_t* font = compiled_value_font(s.palette.value_font, px);
        if (font == nullptr) {
            font = compiled_value_font(FALLBACK_VALUE_FONT, px);
        }
        return font == nullptr ? compiled_label_font(px) : font;
    }

    // needle_dial's numerals (D-106): the palette's value face at the largest numeral step not
    // above `target`, centred on (x, y) as a value is. A face this image does not draw at that
    // size falls back as the value does, to the first style's face; under the bitmap option, which
    // compiles no numeral sizes, to the label font at the label step for `label_target`.
    void numeral(Part part, uint8_t instance, float x, float y, const char* text, float target, float label_target,
                 uint32_t c) {
        const uint16_t px = pick_step(t.type.numeral_px, t.type.numeral_count, target);
        const lv_font_t* font = t.type.numeral_count > 0 ? compiled_value_font(s.palette.value_font, px) : nullptr;
        if (font == nullptr && t.type.numeral_count > 0) {
            font = compiled_value_font(FALLBACK_VALUE_FONT, px);
        }
        float size = static_cast<float>(px);
        if (font == nullptr) {
            const uint16_t lpx = label_px(label_target);
            font = compiled_label_font(lpx);
            size = static_cast<float>(lpx);
        }
        out.text(part, instance, x, y + size * t.type.baseline_of_size, Anchor::MIDDLE, font, c, text);
    }

    // gen.py's c.tl: a label-font text whose baseline is `baseline`.
    void label(Part part, uint8_t instance, float x, float baseline, const char* text, uint16_t px,
               uint32_t c, Anchor anchor = Anchor::MIDDLE) {
        out.text(part, instance, x, baseline, anchor, compiled_label_font(px), c, text);
    }

    // Value text as `font` draws it: the no-data text in the face's own form (fonts.hpp, D-106).
    static const char* drawn(const lv_font_t* font, const char* text) {
        return std::strcmp(text, NO_DATA_TEXT) == 0 ? no_data_text(font) : text;
    }

    // gen.py's c.value: value text centred on y. A single-hue palette draws a warning value
    // inverted, as background text on a foreground box.
    void value(Part part, uint8_t instance, float x, float y, const char* text, uint16_t px,
               bool no_data, bool warn, Anchor anchor = Anchor::MIDDLE) {
        const float baseline = y + static_cast<float>(px) * t.type.baseline_of_size;
        const lv_font_t* font = value_font(px);
        if (warn && s.palette.single_hue) {
            const float wd = static_cast<float>(std::strlen(text)) * px * 0.62f + 20.0f;
            const float x0 = anchor == Anchor::MIDDLE ? x - wd / 2.0f : (anchor == Anchor::END ? x - wd + 10.0f : x - 10.0f);
            out.rect(part, static_cast<uint8_t>(instance + 100), x0, y - px * 0.47f, wd, px * 0.94f,
                     role(Role::FOREGROUND));
            out.text(part, instance, x, baseline, anchor, font, role(Role::BACKGROUND), drawn(font, text));
            return;
        }
        out.text(part, instance, x, baseline, anchor, font, color(part, warn, no_data), drawn(font, text));
    }

    // The unavailable mark: one diagonal line in muted across the widget.
    void slash(Part part, float cx, float cy, float S) {
        const auto& g = t.dial_geometry.unavailable_mark;
        const float d = g.half_span_ratio * S;
        const float w = g.width_ratio * S > 3.0f ? g.width_ratio * S : 3.0f;
        out.line(part, 0, cx - d, cy + d, cx + d, cy - d, color(part), w, true);
    }

    // The warning edge band: a ring 2 to 9 px from the edge, lit or blinking.
    void edge_band(float cx, float cy, float S) {
        if (!s.band_on) {
            return;
        }
        const auto& g = t.dial_geometry.edge_band;
        const float w = g.width_ratio * S;
        const float r = S / 2.0f - g.outer_inset_ratio * S - w / 2.0f;
        out.arc(Part::EDGE_BAND, 0, cx, cy, r, w, 0.0f, 360.0f, color(Part::EDGE_BAND), false);
    }

    void tri(Part part, uint8_t instance, float cx, float cy, float a, float r_tip, float r_base,
             float hw, uint32_t c) {
        float tx, ty, bx, by;
        pt(cx, cy, r_tip, a, tx, ty);
        pt(cx, cy, r_base, a, bx, by);
        const float px = std::cos(deg(a + 90.0f)) * hw;
        const float py = std::sin(deg(a + 90.0f)) * hw;
        out.triangle(part, instance, tx, ty, bx + px, by + py, bx - px, by - py, c);
    }

    // gen.py's hbar: a bar from x0 to x1, inset by round caps. Its blocks or ticks are counted
    // along the track from tx0, tlen long; by default the bar is its own track.
    void hbar(Part part, uint8_t instance, float x0, float x1, float y, float th, uint32_t c,
              float tx0 = NAN, float tlen = NAN) {
        const float ins = round_ends() ? th / 2.0f : 0.0f;
        const float a = x0 + ins;
        const float b = x1 - ins > a ? x1 - ins : a;
        seg(part, instance, a, y, b, y, c, th, (std::isnan(tx0) ? x0 : tx0) + ins, y,
            (std::isnan(tlen) ? x1 - x0 : tlen) - 2.0f * ins);
    }

    // Whether the style draws its arcs and bars as segments or ticks (gen.py's pattern()), and
    // that pattern's pitches: along an arc's centre line, and along a bar's or a column's track.
    bool patterned() const {
        const auto& g = t.dial_geometry;
        return (g.indicator_mode == gauge_styles::IndicatorMode::SEGMENTS && g.segments.present) ||
               (g.indicator_mode == gauge_styles::IndicatorMode::TICKS && g.tick_fill.present);
    }
    float arc_pitch() const {
        const auto& g = t.dial_geometry;
        return g.indicator_mode == gauge_styles::IndicatorMode::SEGMENTS ? g.segments.arc_pitch_px
                                                                         : g.tick_fill.arc_pitch_px;
    }
    float bar_pitch() const {
        const auto& g = t.dial_geometry;
        return g.indicator_mode == gauge_styles::IndicatorMode::SEGMENTS ? g.segments.bar_pitch_px
                                                                         : g.tick_fill.bar_pitch_px;
    }
    // A segment's or a tick's length within one period `unit`: the period less the gap, or the
    // tick's width.
    float dash_on(float unit) const {
        const auto& g = t.dial_geometry;
        return g.indicator_mode == gauge_styles::IndicatorMode::SEGMENTS ? unit - g.segments.gap_px
                                                                         : g.tick_fill.width_px;
    }

    // gen.py's nearest(): x >= 0 to the nearest whole number, a tie going up, and anything within
    // 1/1000 below a tie counted as one. A value that lands on a tie (12.4 on a 10 to 18 scale is
    // 13.5 segments of 6 degrees) lands a hair either side of it in this float and in gen.py's
    // double; the margin sends both the same way.
    static float nearest(float x) {
        return std::floor(x + 0.501f);
    }

    // D-106's size rule (gen.py's count_along()): how many segments or ticks a track `length` px
    // long holds at `pitch`, at least one.
    static float count_along(float length, float pitch) {
        if (!(pitch > 0.0f)) {
            return 1.0f;
        }
        const float count = nearest(length / pitch);
        return count < 1.0f ? 1.0f : count;
    }

    // gen.py's seg_line: nothing when it has no length. In the segments and ticks modes, blocks
    // or ticks counted from the track's start (tx0, ty0), as many as its length tlen holds.
    void seg(Part part, uint8_t instance, float x0, float y0, float x1, float y1, uint32_t c, float w,
             float tx0 = NAN, float ty0 = NAN, float tlen = 0.0f) {
        if (std::hypot(x1 - x0, y1 - y0) < 0.05f) {
            return;
        }
        if (patterned() && tlen > 0.0f && !std::isnan(tx0)) {
            const float unit = tlen / count_along(tlen, bar_pitch());
            const float on = dash_on(unit);
            // gen.py's pattern is the track's: counted from the track's start.
            out.dashed_line(part, instance, x0, y0, x1, y1, c, w, on, unit - on, tx0, ty0);
            return;
        }
        out.line(part, instance, x0, y0, x1, y1, c, w, round_caps());
    }

    // gen.py's arc_step(): the degrees one segment or tick spans on an arc of radius r over
    // `sweep` degrees, as many as its centre line holds; 0 in the fill and needle modes.
    float arc_step(float r, float sweep) const {
        if (!patterned()) {
            return 0.0f;
        }
        return sweep / count_along(deg(sweep) * r, arc_pitch());
    }

    // gen.py's snap(): an angle rounded to the nearest segment or tick edge, `step` degrees apart
    // from `base`.
    static float snap(float a, float base, float step) {
        return step > 0.0f ? base + nearest((a - base) / step) * step : a;
    }

    // gen.py's snapf(): a fraction rounded to whole blocks or ticks of a track tlen long.
    float snap_fraction(float f, float tlen) const {
        if (!patterned()) {
            return f;
        }
        const float count = count_along(tlen, bar_pitch());
        return nearest(f * count) / count;
    }

    // gen.py's ring(): one arc in the style's indicator mode. In the segments and ticks modes
    // (`step`, arc_step() of the sweep, above 0), a dashed arc whose pattern is counted from
    // `base`, the sweep's start, so it lines up with the track's.
    void ring(Part part, uint8_t instance, float cx, float cy, float r, float a0, float a1, uint32_t col,
              float w, float base, float step, bool round) {
        if (step <= 0.0f) {
            out.arc(part, instance, cx, cy, r, w, a0, a1, col, round);
            return;
        }
        if (a1 - a0 < 0.05f) {
            return;
        }
        const float unit = deg(step) * r;
        const float on = dash_on(unit);
        // gen.py's pattern is the track's: counted from `base`.
        out.dashed_arc(part, instance, cx, cy, r, w, a0, a1, col, on, unit - on, base);
    }

    // A glow layer's part: glow_outer or glow_inner by the layer's name, or `part` itself when it
    // is dual's per-ring part (outer_glow, inner_glow), which holds both layers.
    Part glow_part(Part part, const gauge_styles::DialGeometryGlowLayers& layer) const {
        if (part != Part::GLOW_OUTER) {
            return part;
        }
        return std::strcmp(layer.part, "glow_inner") == 0 ? Part::GLOW_INNER : Part::GLOW_OUTER;
    }

    // A glow layer's colour: the indicator's role blended over the background at the layer's
    // opacity, as the palette lists it (glow_outer_accent and so on), or by the same rule for a
    // layer it does not name.
    uint32_t glow_color(const gauge_styles::DialGeometryGlowLayers& layer, Role r) const {
        using gauge_styles::Blend;
        const uint8_t of_role = r == Role::ACCENT2 ? 1 : (r == Role::WARNING ? 2 : 0);
        if (std::strcmp(layer.part, "glow_outer") == 0) {
            return s.palette.blends[static_cast<uint8_t>(Blend::GLOW_OUTER_ACCENT) + of_role];
        }
        if (std::strcmp(layer.part, "glow_inner") == 0) {
            return s.palette.blends[static_cast<uint8_t>(Blend::GLOW_INNER_ACCENT) + of_role];
        }
        return blend_rgb(role(r), role(Role::BACKGROUND), layer.opacity);
    }

    // gen.py's glow_arcs: the style's glow layers behind an indicator arc from a0 to a1, each
    // widened by its ratio of S, round-capped. Drawn first, under the track, by the draw order.
    void glow_arcs(Part part, float cx, float cy, float r, float a0, float a1, float w, Role of, float S) {
        if (a1 - a0 <= 0.3f) {
            return;
        }
        const auto& g = t.dial_geometry;
        for (uint8_t i = 0; i < g.glow_layers_count; i++) {
            const auto& layer = g.glow_layers[i];
            out.arc(glow_part(part, layer), i, cx, cy, r, w + 2.0f * layer.width_add_ratio * S, a0, a1,
                    glow_color(layer, of), true);
        }
    }

    // The bar's glow: the layers behind a horizontal indicator from x0 to x1, widened by a ratio
    // of the 466 px panel (gen.py's REF), not of the bar.
    void glow_lines(float x0, float x1, float y, float th, Role of) {
        if (x1 - x0 <= 0.3f) {
            return;
        }
        const auto& g = t.dial_geometry;
        for (uint8_t i = 0; i < g.glow_layers_count; i++) {
            const auto& layer = g.glow_layers[i];
            out.line(glow_part(Part::GLOW_OUTER, layer), i, x0, y, x1, y, glow_color(layer, of),
                     th + 2.0f * layer.width_add_ratio * REF_PX, true);
        }
    }
};

// ---------------------------------------------------------------------------- dial

// needle_dial's dial: a printed scale of major and minor ticks with numerals in the value face, a
// thin value arc inside it, and a tapered needle on a hub (gen.py's dial_needle). The numerals stay
// in `blocked`, as the golden images draw them.
void paint_needle_dial(Ctx& c) {
    const WidgetScene& s = c.s;
    const auto& g = c.t.dial_geometry;
    const auto& V = g.variants[s.variant == 1 ? 1 : 0];
    const auto& n = g.needle;
    const auto& tk = g.ticks;
    const ChannelSpec& ch = s.spec[0];
    const ChannelLive& live = s.live[0];
    const float S = s.w < s.h ? s.w : s.h;
    const float cx = s.x + s.w / 2.0f;
    const float cy = s.y + s.h / 2.0f;
    const float top = s.y + (s.h - S) / 2.0f;
    const float ro = S / 2.0f - g.inset_ratio * S;
    const float a0 = V.sweep_start_deg;
    const float a1 = V.sweep_end_deg + 360.0f;
    const auto ang = [&](float f) { return a0 + f * (a1 - a0); };
    const uint16_t ls = c.label_px(g.label_h_ratio * S);
    const float ly = top + V.label_cy * S + ls * 0.36f;
    const bool show_label = c.flag(gauge_ui::WIDGET_FLAG_SHOW_LABEL) && c.shows(gauge_styles::SHOW_LABEL);
    const WidgetState st = live.state;
    if (st == WidgetState::UNAVAILABLE) {
        c.slash(Part::UNAVAILABLE_MARK, cx, cy, S);
        if (show_label) {
            c.label(Part::LABEL, 0, cx, ly, ch.label, ls, c.color(Part::LABEL));
        }
        return;
    }
    const int majors = static_cast<int>(s.variant == 1 ? tk.major_count_variant_1 : tk.major_count_variant_0);
    const int per = static_cast<int>(tk.minor_per_major) + 1;
    const int total = (majors - 1) * per;
    for (int i = 0; i <= total && total > 0; i++) {
        const float a = a0 + (a1 - a0) * static_cast<float>(i) / static_cast<float>(total);
        const bool major = i % per == 0;
        const float length = (major ? tk.major_length_ratio : tk.minor_length_ratio) * S;
        float ax, ay, bx, by;
        pt(cx, cy, ro, a, ax, ay);
        pt(cx, cy, ro - length, a, bx, by);
        const Part part = major ? Part::TICKS_MAJOR : Part::TICKS_MINOR;
        c.out.line(part, static_cast<uint8_t>(i), ax, ay, bx, by, c.color(part),
                   major ? tk.major_width_px : tk.minor_width_px, false);
    }
    const float rs = ro - g.scale_arc.r_inset_ratio * S;
    const float sw = g.scale_arc.width_ratio * S;
    if (ch.has_warn_hi) {
        c.out.arc(Part::WARNING_BAND_HI, 0, cx, cy, rs, sw, ang(fraction(ch, ch.warn_hi)), a1,
                  c.color(Part::WARNING_BAND_HI), false);
    }
    if (ch.has_warn_lo) {
        c.out.arc(Part::WARNING_BAND_LO, 0, cx, cy, rs, sw, a0, ang(fraction(ch, ch.warn_lo)),
                  c.color(Part::WARNING_BAND_LO), false);
    }
    if (c.shows(gauge_styles::SHOW_TICK_LABELS)) {
        const int count = static_cast<int>(s.variant == 1 ? tk.numerals_variant_1 : tk.numerals_variant_0);
        const bool thousands = std::fabs(ch.minimum) >= 1000.0f || std::fabs(ch.maximum) >= 1000.0f;
        for (int i = 0; i < count && count > 1; i++) {
            const float f = static_cast<float>(i) / static_cast<float>(count - 1);
            const float v = ch.minimum + f * (ch.maximum - ch.minimum);
            float nx, ny;
            pt(cx, cy, ro - tk.numeral_r_inset_ratio * S, ang(f), nx, ny);
            char numeral[16];
            fmt(numeral, sizeof(numeral), thousands ? v / 1000.0f : v, 0);
            c.numeral(Part::TICK_LABELS, static_cast<uint8_t>(i), nx, ny, numeral,
                      tk.numeral_h_ratio * S * s.palette.value_scale, tk.numeral_h_ratio * S, c.color(Part::TICK_LABELS));
        }
    }
    const auto hub = [&]() {
        c.out.disc(Part::HUB, 0, cx, cy, n.hub_r_ratio * S, c.color(Part::HUB));
        c.out.disc(Part::HUB_DOT, 0, cx, cy, n.hub_dot_r_ratio * S, c.color(Part::HUB_DOT));
    };
    if (st == WidgetState::BLOCKED) {
        hub();
        return;
    }
    if (ch.has_target) {
        c.tri(Part::TARGET_MARKER, 0, cx, cy, ang(fraction(ch, ch.target)), ro - (tk.major_length_ratio + 0.045f) * S,
              ro - (tk.major_length_ratio + 0.005f) * S, 0.022f * S, c.color(Part::TARGET_MARKER));
    }
    if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_PEAK) && std::isfinite(live.peak) && c.shows(gauge_styles::SHOW_PEAK_MARKER)) {
        const auto& pk = g.peak_marker;
        const float rt = ro - pk.gap_ratio * S;
        c.tri(Part::PEAK_MARKER, 0, cx, cy, ang(fraction(ch, live.peak)), rt, rt - pk.height_ratio * S,
              pk.half_width_ratio * S, c.color(Part::PEAK_MARKER));
    }
    bool warn = false;
    char text[16];
    std::strcpy(text, NO_DATA_TEXT);
    if (st == WidgetState::VALUE) {
        warn = live.warning;
        fmt(text, sizeof(text), live.value, ch.decimals);
        // The needle and the value arc follow the indicator, which eases; the text does not.
        const float a = ang(fraction(ch, live.indicator));
        const float o = ang(fraction(ch, origin_of(ch, true)));
        const float fa = o < a ? o : a;
        const float fb = o < a ? a : o;
        if (fb - fa > 0.3f) {
            c.out.arc(Part::VALUE_ARC, 0, cx, cy, rs, sw, fa, fb, c.color(Part::VALUE_ARC, warn), false);
        }
        float tx, ty, bx, by;
        pt(cx, cy, ro - n.tip_inset_ratio * S, a, tx, ty);
        pt(cx, cy, -n.tail_ratio * S, a, bx, by);
        const float px = std::cos(deg(a + 90.0f));
        const float py = std::sin(deg(a + 90.0f));
        const float bh = n.base_half_width_ratio * S;
        const float th = n.tip_half_width_ratio * S;
        if (c.out.begin_points()) {
            c.out.add_point(bx + px * bh, by + py * bh);
            c.out.add_point(bx - px * bh, by - py * bh);
            c.out.add_point(tx - px * th, ty - py * th);
            c.out.add_point(tx + px * th, ty + py * th);
            c.out.polygon(Part::NEEDLE, 0, c.color(Part::NEEDLE, warn));
        }
        if (live.beyond != ScaleEnd::INSIDE) {
            const auto& k = g.over_range_chevron;
            const bool above = live.beyond == ScaleEnd::ABOVE;
            const float aa = above ? a1 + k.offset_deg : a0 - k.offset_deg;
            const float d = above ? 4.0f : -4.0f;
            float ux, uy, vx, vy;
            pt(cx, cy, ro - 0.04f * S, aa + d, ux, uy);
            pt(cx, cy, ro - 0.04f * S, aa - d, vx, vy);
            const float dx = std::cos(deg(aa)) * k.half_width_ratio * S;
            const float dy = std::sin(deg(aa)) * k.half_width_ratio * S;
            c.out.triangle(Part::OVER_RANGE_CHEVRON, 0, ux, uy, vx + dx, vy + dy, vx - dx, vy - dy,
                           c.color(Part::OVER_RANGE_CHEVRON));
        }
    }
    hub();
    if (warn) {
        c.edge_band(cx, cy, S);
    }
    if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_VALUE)) {
        const uint16_t vsz = c.value_px(g.value_h_ratio * S * s.palette.value_scale);
        const float vy = top + V.value_cy * S;
        c.value(Part::VALUE, 0, cx, vy, text, vsz, st == WidgetState::NO_DATA, warn);
        if (c.shows(gauge_styles::SHOW_UNIT) && st == WidgetState::VALUE) {
            c.label(Part::UNIT, 0, cx + static_cast<float>(std::strlen(text)) * vsz * 0.27f + 8.0f,
                    vy + vsz * c.t.type.baseline_of_size, live.unit, NEEDLE_UNIT_PX, c.color(Part::UNIT),
                    Anchor::START);
        }
    }
    if (show_label) {
        c.label(Part::LABEL, 0, cx, ly, ch.label, ls, c.color(Part::LABEL));
    }
}

void paint_dial(Ctx& c) {
    const WidgetScene& s = c.s;
    const auto& g = c.t.dial_geometry;
    if (g.indicator_mode == gauge_styles::IndicatorMode::NEEDLE && g.needle.present && g.ticks.present) {
        paint_needle_dial(c);
        return;
    }
    const auto& V = g.variants[s.variant == 1 ? 1 : 0];
    const ChannelSpec& ch = s.spec[0];
    const ChannelLive& live = s.live[0];
    const float S = s.w < s.h ? s.w : s.h;
    const float cx = s.x + s.w / 2.0f;
    const float cy = s.y + s.h / 2.0f;
    const float tw = g.track_width_ratio * S;
    const float iw = g.indicator_width_ratio * S;
    const float wm = tw > iw ? tw : iw;
    const float R = S / 2.0f - g.inset_ratio * S - wm / 2.0f;
    const float a0 = V.sweep_start_deg;
    const float a1 = V.sweep_end_deg + 360.0f;
    const auto ang = [&](float f) { return a0 + f * (a1 - a0); };
    const float top = s.y + (s.h - S) / 2.0f;
    const uint16_t ls = c.label_px(g.label_h_ratio * S);
    const bool round = g.end_caps == gauge_styles::EndCaps::ROUND;
    const WidgetState st = live.state;
    const bool show_label = c.flag(gauge_ui::WIDGET_FLAG_SHOW_LABEL) && c.shows(gauge_styles::SHOW_LABEL);

    if (st == WidgetState::UNAVAILABLE) {
        c.slash(Part::UNAVAILABLE_MARK, cx, cy, S);
        if (show_label) {
            c.label(Part::LABEL, 0, cx, top + V.label_cy * S + ls * 0.36f, ch.label, ls, c.color(Part::LABEL));
        }
        return;
    }
    const float step = c.arc_step(R, a1 - a0);
    c.ring(Part::TRACK, 0, cx, cy, R, a0, a1, c.color(Part::TRACK), tw, a0, step, round);
    if (ch.has_warn_hi) {
        c.ring(Part::WARNING_BAND_HI, 0, cx, cy, R, Ctx::snap(ang(fraction(ch, ch.warn_hi)), a0, step), a1,
               c.color(Part::WARNING_BAND_HI), tw, a0, step, round);
    }
    if (ch.has_warn_lo) {
        c.ring(Part::WARNING_BAND_LO, 0, cx, cy, R, a0, Ctx::snap(ang(fraction(ch, ch.warn_lo)), a0, step),
               c.color(Part::WARNING_BAND_LO), tw, a0, step, round);
    }
    if (st == WidgetState::BLOCKED) {
        return;
    }
    bool warn = false;
    if (st == WidgetState::VALUE) {
        warn = live.warning;
        const float fv = fraction(ch, live.indicator);
        float fa = Ctx::snap(ang(fraction(ch, origin_of(ch, true))), a0, step);
        float fb = Ctx::snap(ang(fv), a0, step);
        if (fa > fb) {
            const float tmp = fa;
            fa = fb;
            fb = tmp;
        }
        const uint32_t col = c.color(Part::INDICATOR, warn);
        c.glow_arcs(Part::GLOW_OUTER, cx, cy, R, fa, fb, iw, warn ? Role::WARNING : Role::ACCENT, S);
        if (fb - fa > 0.3f) {
            c.ring(Part::INDICATOR, 0, cx, cy, R, fa, fb, col, iw, a0, step, round);
        } else if (step <= 0.0f) {
            float ix, iy;
            pt(cx, cy, R, fa, ix, iy);
            c.out.disc(Part::INDICATOR, 1, ix, iy, iw / 2.0f, col);
        }
        if (live.beyond != ScaleEnd::INSIDE) {
            const auto& k = g.over_range_chevron;
            const bool above = live.beyond == ScaleEnd::ABOVE;
            const float a = above ? a1 + k.offset_deg : a0 - k.offset_deg;
            const float d = above ? 4.0f : -4.0f;
            float tx, ty, bx, by;
            pt(cx, cy, R, a + d, tx, ty);
            pt(cx, cy, R, a - d, bx, by);
            const float dx = std::cos(deg(a)) * k.half_width_ratio * S;
            const float dy = std::sin(deg(a)) * k.half_width_ratio * S;
            c.out.triangle(Part::OVER_RANGE_CHEVRON, 0, tx, ty, bx + dx, by + dy, bx - dx, by - dy,
                           c.color(Part::OVER_RANGE_CHEVRON));
        }
    }
    const float og = origin_of(ch, true);
    if (og > ch.minimum) {
        const auto& z = g.zero_mark;
        float ax, ay, bx, by;
        pt(cx, cy, R + wm / 2.0f + z.outer_ratio * S, ang(fraction(ch, og)), ax, ay);
        pt(cx, cy, R - wm / 2.0f - z.inner_ratio * S, ang(fraction(ch, og)), bx, by);
        c.out.line(Part::ZERO_MARK, 0, ax, ay, bx, by, c.color(Part::ZERO_MARK), z.width_px, false);
    }
    if (ch.has_target) {
        const auto& tm = g.target_marker;
        float ax, ay, bx, by;
        pt(cx, cy, R + wm / 2.0f + tm.overshoot_ratio * S, ang(fraction(ch, ch.target)), ax, ay);
        pt(cx, cy, R - wm / 2.0f - tm.overshoot_ratio * S, ang(fraction(ch, ch.target)), bx, by);
        c.out.line(Part::TARGET_MARKER, 0, ax, ay, bx, by, c.color(Part::TARGET_MARKER), tm.width_px, false);
    }
    const bool has_peak = c.flag(gauge_ui::WIDGET_FLAG_SHOW_PEAK) && std::isfinite(live.peak);
    if (has_peak && c.shows(gauge_styles::SHOW_PEAK_MARKER)) {
        const auto& pk = g.peak_marker;
        const float rt = R - wm / 2.0f - pk.gap_ratio * S;
        c.tri(Part::PEAK_MARKER, 0, cx, cy, ang(fraction(ch, live.peak)), rt, rt - pk.height_ratio * S,
              pk.half_width_ratio * S, c.color(Part::PEAK_MARKER));
    }
    if (warn) {
        c.edge_band(cx, cy, S);
    }
    char text[16];
    if (st == WidgetState::NO_DATA) {
        std::strcpy(text, NO_DATA_TEXT);
    } else {
        fmt(text, sizeof(text), live.value, ch.decimals);
    }
    const bool show_value = c.flag(gauge_ui::WIDGET_FLAG_SHOW_VALUE);
    if (show_value) {
        const uint16_t px = c.value_px(g.value_h_ratio * S * s.palette.value_scale);
        c.value(Part::VALUE, 0, cx, top + V.value_cy * S, text, px, st == WidgetState::NO_DATA, warn);
    }
    if (show_label) {
        c.label(Part::LABEL, 0, cx, top + V.label_cy * S + ls * 0.36f, ch.label, ls, c.color(Part::LABEL));
    }
    if (show_value && c.shows(gauge_styles::SHOW_UNIT)) {
        c.label(Part::UNIT, 0, cx, top + V.unit_cy * S + ls * 0.36f, live.unit, ls, c.color(Part::UNIT));
    }
    if (show_value && has_peak && c.shows(gauge_styles::SHOW_SECONDARY)) {
        const uint16_t ss = c.label_px(g.secondary_h_ratio * S);
        char pk[24];
        char num[16];
        fmt(num, sizeof(num), live.peak, ch.decimals);
        std::snprintf(pk, sizeof(pk), "PK %s", num);
        c.label(Part::SECONDARY, 0, cx, top + V.secondary_cy * S + ss * 0.36f, pk, ss, c.color(Part::SECONDARY));
    }
}

// ---------------------------------------------------------------------------- number

void paint_number(Ctx& c) {
    const WidgetScene& s = c.s;
    const auto& g = c.t.number_geometry;
    const ChannelSpec& ch = s.spec[0];
    const ChannelLive& live = s.live[0];
    const float x = s.x, y = s.y, w = s.w, h = s.h;
    const float cx = x + w / 2.0f;
    const bool has_label = c.flag(gauge_ui::WIDGET_FLAG_SHOW_LABEL) && c.shows(gauge_styles::SHOW_LABEL);
    const float label_target = g.label_h_of_height * h;
    const uint16_t ls = c.label_px(label_target < c.t.type.label_px[0] ? label_target : c.t.type.label_px[0]);
    const WidgetState st = live.state;

    if (st == WidgetState::UNAVAILABLE) {
        c.slash(Part::UNAVAILABLE_MARK, cx, y + h / 2.0f, (w < h ? w : h) * 0.8f);
        if (has_label) {
            c.label(Part::LABEL, 0, cx, y + g.label_by * h, ch.label, ls, c.color(Part::LABEL));
        }
        return;
    }
    const auto& lb = g.level_bar;
    const bool bar_on = c.flag(gauge_ui::WIDGET_FLAG_SHOW_LEVEL_BAR);
    const float th = lb.thickness_of_height * h > lb.min_thickness_px ? lb.thickness_of_height * h : lb.min_thickness_px;
    const float bw = lb.width_of_width * w;
    const float by = y + lb.cy * h;
    if (bar_on) {
        c.hbar(Part::LEVEL_TRACK, 0, cx - bw / 2.0f, cx + bw / 2.0f, by, th, c.color(Part::LEVEL_TRACK));
    }
    if (st == WidgetState::BLOCKED) {
        return;
    }
    bool warn = false;
    char text[16];
    std::strcpy(text, NO_DATA_TEXT);
    if (st == WidgetState::VALUE) {
        warn = live.warning;
        fmt(text, sizeof(text), live.value, ch.decimals);
        if (bar_on) {
            const float f = c.snap_fraction(fraction(ch, live.indicator), bw);
            const float len = bw * f > th ? bw * f : th;
            c.hbar(Part::LEVEL_INDICATOR, 0, cx - bw / 2.0f, cx - bw / 2.0f + len, by, th,
                   c.color(Part::LEVEL_INDICATOR, warn), cx - bw / 2.0f, bw);
        }
    }
    char lo[16], hi[16];
    fmt(hi, sizeof(hi), ch.maximum, ch.decimals);
    fmt(lo, sizeof(lo), ch.minimum, ch.decimals);
    const float widest = static_cast<float>(std::strlen(hi) > std::strlen(lo) ? std::strlen(hi) : std::strlen(lo));
    const float by_height = g.value_h_of_height * h;
    const float by_width = w * g.value_width_fill / (widest * g.glyph_advance);
    const uint16_t vsz = c.value_px((by_height < by_width ? by_height : by_width) * s.palette.value_scale);
    if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_VALUE)) {
        c.value(Part::VALUE, 0, cx, y + (has_label ? g.value_cy : 0.5f) * h, text, vsz,
                st == WidgetState::NO_DATA, warn);
    }
    if (has_label) {
        c.label(Part::LABEL, 0, cx, y + g.label_by * h, ch.label, ls, c.color(Part::LABEL));
    }
    if (c.shows(gauge_styles::SHOW_UNIT)) {
        c.label(Part::UNIT, 0, cx, y + g.unit_by * h + ls * 0.36f, live.unit, ls, c.color(Part::UNIT));
    }
    if (c.shows(gauge_styles::SHOW_SECONDARY) && c.flag(gauge_ui::WIDGET_FLAG_SHOW_PEAK) &&
        std::isfinite(live.peak) && !bar_on) {
        char pk[24], num[16];
        fmt(num, sizeof(num), live.peak, ch.decimals);
        std::snprintf(pk, sizeof(pk), "PK %s", num);
        c.label(Part::SECONDARY, 0, cx, y + g.secondary_by * h, pk, c.t.type.label_px[0], c.color(Part::SECONDARY));
    }
    if (warn && s.band_on) {
        const float m = w < h ? w : h;
        if (m < 380.0f) {
            c.out.rect_border(Part::EDGE_BAND, 0, x + 3.0f, y + 3.0f, w - 6.0f, h - 6.0f, 10.0f, 5.0f,
                              c.color(Part::EDGE_BAND));
        } else {
            c.edge_band(cx, y + h / 2.0f, m);
        }
    }
}

// ---------------------------------------------------------------------------- bar

void paint_bar(Ctx& c) {
    const WidgetScene& s = c.s;
    const auto& g = c.t.bar_geometry;
    const ChannelSpec& ch = s.spec[0];
    const ChannelLive& live = s.live[0];
    const float x = s.x, y = s.y, w = s.w, h = s.h;
    const bool rnd = c.round_ends();
    const WidgetState st = live.state;
    const bool show_value = c.flag(gauge_ui::WIDGET_FLAG_SHOW_VALUE) && c.shows(gauge_styles::SHOW_VALUE);
    const bool show_label = c.flag(gauge_ui::WIDGET_FLAG_SHOW_LABEL) && c.shows(gauge_styles::SHOW_LABEL);
    char text[16];
    std::strcpy(text, NO_DATA_TEXT);
    bool warn = false;
    if (st == WidgetState::VALUE) {
        warn = live.warning;
        fmt(text, sizeof(text), live.value, ch.decimals);
    }

    if (s.variant == 1) {
        const auto& gv = g.vertical;
        const float th = gv.thickness_of_width * w;
        const float tt = std::isnan(g.track_thickness_px) ? th : g.track_thickness_px;
        const float bx = x + w / 2.0f;
        const float y0 = y + gv.bar_bottom * h;
        const float y1 = y + gv.bar_top * h;
        const uint16_t ls = c.label_px(0.3f * w);
        const uint16_t vsz = c.value_px(0.5f * w);
        const float ins = rnd ? th / 2.0f : 0.0f;
        const float tl = y0 - y1 - 2.0f * ins;
        const auto ys = [&](float v) { return y0 - ins - c.snap_fraction(fraction(ch, v), tl) * tl; };
        if (st == WidgetState::UNAVAILABLE) {
            c.slash(Part::UNAVAILABLE_MARK, bx, y + h / 2.0f, w);
            c.label(Part::LABEL, 0, bx, y + gv.label_by * h, ch.label, ls, c.color(Part::LABEL));
            return;
        }
        c.seg(Part::TRACK, 0, bx, y0 - ins, bx, y1 + ins, c.color(Part::TRACK), tt, bx, y0 - ins, tl);
        if (ch.has_warn_hi) {
            c.seg(Part::WARNING_BAND_HI, 0, bx, ys(ch.warn_hi), bx, y1 + ins, c.color(Part::WARNING_BAND_HI), tt,
                  bx, y0 - ins, tl);
        }
        if (st == WidgetState::BLOCKED) {
            return;
        }
        if (st == WidgetState::VALUE) {
            float a = ys(origin_of(ch, true));
            float b = ys(live.indicator);
            if (a < b) {
                const float tmp = a;
                a = b;
                b = tmp;
            }
            c.seg(Part::INDICATOR, 0, bx, a, bx, b, c.color(Part::INDICATOR, warn), th, bx, y0 - ins, tl);
        }
        c.value(Part::VALUE, 0, bx, y + gv.value_by * h - 6.0f, text, vsz, st == WidgetState::NO_DATA, warn);
        c.label(Part::LABEL, 0, bx, y + gv.label_by * h, ch.label, ls, c.color(Part::LABEL));
        return;
    }

    const bool text_shown = c.flag(gauge_ui::WIDGET_FLAG_SHOW_VALUE) || c.flag(gauge_ui::WIDGET_FLAG_SHOW_LABEL);
    const float th = g.thickness_of_height * h < g.max_thickness_px ? g.thickness_of_height * h : g.max_thickness_px;
    const float tt = std::isnan(g.track_thickness_px) ? th : g.track_thickness_px;
    const float by = y + (text_shown ? g.bar_cy : 0.5f) * h;
    const uint16_t ls = c.label_px(g.label_h_of_height * h);
    const uint16_t vsz = c.value_px(g.value_h_of_height * h * s.palette.value_scale);
    const float ty = y + g.text_by * h;
    const float ins = rnd ? th / 2.0f : 0.0f;
    if (st == WidgetState::UNAVAILABLE) {
        c.slash(Part::UNAVAILABLE_MARK, x + w / 2.0f, y + h / 2.0f, w < h ? w : h);
        if (show_label) {
            c.label(Part::LABEL, 0, x + ins, ty, ch.label, ls, c.color(Part::LABEL), Anchor::START);
        }
        return;
    }
    const float tl = w - 2.0f * ins;
    const auto xs = [&](float v) { return x + ins + c.snap_fraction(fraction(ch, v), tl) * tl; };
    c.seg(Part::TRACK, 0, x + ins, by, x + w - ins, by, c.color(Part::TRACK), tt, x + ins, by, tl);
    if (ch.has_warn_hi) {
        c.seg(Part::WARNING_BAND_HI, 0, xs(ch.warn_hi), by, x + w - ins, by, c.color(Part::WARNING_BAND_HI), tt,
              x + ins, by, tl);
    }
    if (ch.has_warn_lo) {
        c.seg(Part::WARNING_BAND_LO, 0, x + ins, by, xs(ch.warn_lo), by, c.color(Part::WARNING_BAND_LO), tt,
              x + ins, by, tl);
    }
    if (st == WidgetState::BLOCKED) {
        return;
    }
    if (st == WidgetState::VALUE) {
        float a = xs(origin_of(ch, true));
        float b = xs(live.indicator);
        if (a > b) {
            const float tmp = a;
            a = b;
            b = tmp;
        }
        c.glow_lines(a, b, by, th, warn ? Role::WARNING : Role::ACCENT);
        c.seg(Part::INDICATOR, 0, a, by, b, by, c.color(Part::INDICATOR, warn), th, x + ins, by, tl);
        if (live.beyond != ScaleEnd::INSIDE) {
            const bool above = live.beyond == ScaleEnd::ABOVE;
            const float ex = above ? x + w + 4.0f : x - 4.0f;
            const float d = above ? 12.0f : -12.0f;
            c.out.triangle(Part::OVER_RANGE_CHEVRON, 0, ex + d, by, ex, by - 10.0f, ex, by + 10.0f,
                           c.color(Part::OVER_RANGE_CHEVRON));
        }
        if (!std::isnan(g.track_thickness_px)) {
            // A thin bar (fine_line, needle_dial) points at its value with a triangle above it.
            const float px = xs(live.indicator);
            const float t0 = by - th / 2.0f - POINTER_GAP_PX;
            c.out.triangle(Part::POINTER, 0, px, t0, px - POINTER_HALF_WIDTH_PX, t0 - POINTER_HEIGHT_PX,
                           px + POINTER_HALF_WIDTH_PX, t0 - POINTER_HEIGHT_PX, c.color(Part::POINTER));
        }
    }
    const float og = origin_of(ch, true);
    if (og > ch.minimum) {
        const auto& m = g.origin_mark;
        c.out.line(Part::ORIGIN_MARK, 0, xs(og), by - th / 2.0f - m.overshoot_px, xs(og),
                   by + th / 2.0f + m.overshoot_px, c.color(Part::ORIGIN_MARK), m.width_px, false);
    }
    if (ch.has_target) {
        const float tx = xs(ch.target);
        const float t0 = by + th / 2.0f + 5.0f;
        const float hh = th * g.target_marker.height_of_thickness > 12.0f ? th * g.target_marker.height_of_thickness : 12.0f;
        c.out.triangle(Part::TARGET_MARKER, 0, tx, t0, tx - hh * 0.6f, t0 + hh, tx + hh * 0.6f, t0 + hh,
                       c.color(Part::TARGET_MARKER));
    }
    if (show_label) {
        c.label(Part::LABEL, 0, x + ins, ty, ch.label, ls, c.color(Part::LABEL), Anchor::START);
    }
    if (show_value) {
        c.value(Part::VALUE, 0, x + w - ins, ty - vsz * c.t.type.baseline_of_size, text, vsz,
                st == WidgetState::NO_DATA, warn, Anchor::END);
    }
}

// ---------------------------------------------------------------------------- lamp

void paint_lamp(Ctx& c) {
    const WidgetScene& s = c.s;
    const auto& g = c.t.lamp_geometry;
    const ChannelSpec& ch = s.spec[0];
    const ChannelLive& live = s.live[0];
    const float x = s.x, y = s.y, w = s.w, h = s.h;
    const float r = g.disc_r_of_height * h;
    const bool lab = c.flag(gauge_ui::WIDGET_FLAG_SHOW_LABEL) && c.shows(gauge_styles::SHOW_LABEL);
    const float dx = lab ? x + g.disc_cx_of_height * h : x + w / 2.0f;
    const float dy = y + h / 2.0f;
    const uint16_t ls = c.label_px(g.label_h_of_height * h);
    const WidgetState st = live.state;
    const bool on = st == WidgetState::VALUE && live.value != 0.0f;
    if (st == WidgetState::UNAVAILABLE) {
        c.out.line(Part::UNAVAILABLE_MARK, 0, dx - r, dy + r, dx + r, dy - r, c.color(Part::UNAVAILABLE_MARK), 4.0f, true);
    } else if (st == WidgetState::BLOCKED) {
        c.out.arc(Part::DISC, 0, dx, dy, r - 1.5f, 3.0f, 0.0f, 360.0f, c.color(Part::DISC, false, false, false, true), false);
        return;
    } else if (st == WidgetState::NO_DATA) {
        c.out.arc(Part::DISC, 0, dx, dy, r - 1.5f, 3.0f, 0.0f, 360.0f, c.color(Part::DISC, false, true), false);
        c.out.line(Part::NO_DATA_MARK, 0, dx - r * 0.45f, dy, dx + r * 0.45f, dy, c.color(Part::NO_DATA_MARK), 4.0f, true);
    } else {
        c.out.disc(Part::DISC, 1, dx, dy, r, c.color(Part::DISC, false, false, !on));
    }
    if (lab) {
        c.label(Part::LABEL, 0, x + g.label_x_of_height * h, dy + ls * 0.36f, ch.label, ls,
                c.color(Part::LABEL, false, false, !on), Anchor::START);
    }
}

// ---------------------------------------------------------------------------- dual

void paint_dual(Ctx& c) {
    const WidgetScene& s = c.s;
    const auto& g = c.t.dual_geometry;
    const float S = s.w < s.h ? s.w : s.h;
    const float cx = s.x + s.w / 2.0f;
    const float cy = s.y + s.h / 2.0f;
    const float top = s.y + (s.h - S) / 2.0f;
    const float tw = g.track_width_ratio * S;
    const float iw = g.indicator_width_ratio * S;
    const float wm = tw > iw ? tw : iw;
    const float R1 = S / 2.0f - g.inset_ratio * S - wm / 2.0f;
    const float R2 = R1 - wm - g.gap_ratio * S;
    const float a0 = 135.0f;
    const float a1 = 405.0f;
    const auto ang = [&](float f) { return a0 + f * (a1 - a0); };
    const bool round = g.end_caps == gauge_styles::EndCaps::ROUND;
    const WidgetState st0 = s.live[0].state;
    const WidgetState st1 = s.live[1].state;
    const bool all_unavailable = st0 == WidgetState::UNAVAILABLE && st1 == WidgetState::UNAVAILABLE;
    const bool any_missing = st0 == WidgetState::BLOCKED || st0 == WidgetState::UNAVAILABLE ||
                             st1 == WidgetState::BLOCKED || st1 == WidgetState::UNAVAILABLE;
    if (all_unavailable) {
        c.slash(Part::UNAVAILABLE_MARK, cx, cy, S);
    }
    const uint16_t vsz = c.value_px(g.value_h_ratio * S * s.palette.value_scale);
    const uint16_t ls = c.label_px(g.label_h_ratio * S);
    bool any_warn = false;
    for (uint8_t i = 0; i < 2 && i < s.channel_count; i++) {
        const ChannelSpec& ch = s.spec[i];
        const ChannelLive& live = s.live[i];
        const float R = i == 0 ? R1 : R2;
        const bool outer = i == 0;
        const WidgetState st = live.state;
        // Each ring counts its own segments or ticks, from its own length.
        const float step = c.arc_step(R, a1 - a0);
        if (st != WidgetState::UNAVAILABLE) {
            c.ring(outer ? Part::OUTER_TRACK : Part::INNER_TRACK, 0, cx, cy, R, a0, a1,
                   c.color(outer ? Part::OUTER_TRACK : Part::INNER_TRACK), tw, a0, step, round);
            const Part band = outer ? Part::OUTER_WARNING_BAND : Part::INNER_WARNING_BAND;
            if (ch.has_warn_hi) {
                c.ring(band, 0, cx, cy, R, Ctx::snap(ang(fraction(ch, ch.warn_hi)), a0, step), a1, c.color(band), tw,
                       a0, step, round);
            }
            if (ch.has_warn_lo) {
                c.ring(band, 1, cx, cy, R, a0, Ctx::snap(ang(fraction(ch, ch.warn_lo)), a0, step), c.color(band), tw,
                       a0, step, round);
            }
        }
        if (st == WidgetState::BLOCKED) {
            continue;
        }
        bool warn = false;
        char text[16];
        std::strcpy(text, NO_DATA_TEXT);
        const Part ind = outer ? Part::OUTER_INDICATOR : Part::INNER_INDICATOR;
        if (st == WidgetState::VALUE) {
            warn = live.warning;
            any_warn = any_warn || warn;
            fmt(text, sizeof(text), live.value, ch.decimals);
            float fa = Ctx::snap(ang(fraction(ch, origin_of(ch, true))), a0, step);
            float fb = Ctx::snap(ang(fraction(ch, live.indicator)), a0, step);
            if (fa > fb) {
                const float tmp = fa;
                fa = fb;
                fb = tmp;
            }
            c.glow_arcs(outer ? Part::OUTER_GLOW : Part::INNER_GLOW, cx, cy, R, fa, fb, iw,
                        warn ? Role::WARNING : (outer ? Role::ACCENT : Role::ACCENT2), S);
            if (fb - fa > 0.3f) {
                c.ring(ind, 0, cx, cy, R, fa, fb, c.color(ind, warn), iw, a0, step, round);
            } else if (step <= 0.0f) {
                float ix, iy;
                pt(cx, cy, R, fa, ix, iy);
                c.out.disc(ind, 1, ix, iy, iw / 2.0f, c.color(ind, warn));
            }
        }
        const float vy = top + (outer ? g.value0_cy : g.value1_cy) * S;
        const float ly = top + (outer ? g.label0_cy : g.label1_cy) * S;
        if (st == WidgetState::UNAVAILABLE) {
            if (!all_unavailable) {
                const Part mark = outer ? Part::OUTER_UNAVAILABLE_MARK : Part::INNER_UNAVAILABLE_MARK;
                c.out.line(mark, 0, cx - 0.07f * S, vy + 0.035f * S, cx + 0.07f * S, vy - 0.035f * S,
                           c.color(mark), 5.0f, true);
            }
        } else if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_VALUE)) {
            c.value(outer ? Part::OUTER_VALUE : Part::INNER_VALUE, 0, cx, vy, text, vsz,
                    st == WidgetState::NO_DATA, warn);
        }
        if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_LABEL) && c.shows(gauge_styles::SHOW_LABEL)) {
            // gen.py places the dot from an estimate of the label's width, and so does this.
            const float tw_est = static_cast<float>(std::strlen(ch.label)) * ls * 0.68f;
            const float r = g.dot_r_ratio * S;
            const float lx = cx - (tw_est + 3.0f * r) / 2.0f;
            const Part dot = outer ? Part::OUTER_DOT : Part::INNER_DOT;
            c.out.disc(dot, 0, lx + r, ly, r, c.color(dot));
            c.label(outer ? Part::OUTER_LABEL : Part::INNER_LABEL, 0, lx + 3.0f * r, ly + ls * 0.36f, ch.label,
                    ls, c.color(outer ? Part::OUTER_LABEL : Part::INNER_LABEL), Anchor::START);
        }
    }
    if (!any_missing && c.flag(gauge_ui::WIDGET_FLAG_SHOW_VALUE)) {
        const float dy = top + g.divider_cy * S;
        c.out.line(Part::DIVIDER, 0, cx - 0.16f * S, dy, cx + 0.16f * S, dy, c.color(Part::DIVIDER), 2.5f, false);
    }
    if (any_warn) {
        c.edge_band(cx, cy, S);
    }
}

// ---------------------------------------------------------------------------- columns

void paint_columns(Ctx& c) {
    const WidgetScene& s = c.s;
    const auto& g = c.t.columns_geometry;
    const float x = s.x, y = s.y, w = s.w, h = s.h;
    const uint8_t nn = s.channel_count;
    if (nn == 0) {
        return;
    }
    const ChannelSpec& ch0 = s.spec[0];
    const float ax0 = x + g.area.x0 * w, ax1 = x + g.area.x1 * w, ay0 = y + g.area.y0 * h, ay1 = y + g.area.y1 * h;
    const float pitch = (ax1 - ax0) / nn;
    const float cw = pitch * g.column_fill_of_pitch;
    const float tw = std::isnan(g.track_width_px) ? cw : g.track_width_px;
    const uint16_t ls = c.label_px(0.062f * (w < h ? w : h));
    const float ins = c.round_ends() ? cw / 2.0f : 0.0f;
    const float tl = ay1 - ay0 - 2.0f * ins;
    bool all_unavailable = true;
    bool all_blocked = true;
    for (uint8_t i = 0; i < nn; i++) {
        all_unavailable = all_unavailable && s.live[i].state == WidgetState::UNAVAILABLE;
        all_blocked = all_blocked && s.live[i].state == WidgetState::BLOCKED;
    }
    if (all_unavailable) {
        c.slash(Part::UNAVAILABLE_MARK, x + w / 2.0f, y + h / 2.0f, w < h ? w : h);
        c.label(Part::LABEL, 0, x + w / 2.0f, y + g.header_by * h, ch0.label, ls, c.color(Part::LABEL));
        return;
    }
    int hi = -1;
    uint8_t live_count = 0;
    float lo_value = 0.0f, hi_value = 0.0f;
    for (uint8_t i = 0; i < nn; i++) {
        if (s.live[i].state != WidgetState::VALUE) {
            continue;
        }
        const float v = s.live[i].value;
        if (live_count == 0 || v > hi_value) {
            hi_value = v;
            hi = i;
        }
        if (live_count == 0 || v < lo_value) {
            lo_value = v;
        }
        live_count++;
    }
    bool any_warn = false;
    for (uint8_t i = 0; i < nn; i++) {
        const ChannelLive& live = s.live[i];
        const float cxm = ax0 + pitch * (i + 0.5f);
        if (live.state != WidgetState::UNAVAILABLE) {
            c.seg(Part::COL_TRACK, i, cxm, ay1 - ins, cxm, ay0 + ins, c.color(Part::COL_TRACK), tw, cxm, ay1 - ins,
                  tl);
        } else {
            c.out.line(Part::COL_UNAVAILABLE_MARK, i, cxm - cw * 0.4f, ay1 - 0.06f * h, cxm + cw * 0.4f,
                       ay1 - 0.06f * h - cw * 0.8f, c.color(Part::COL_UNAVAILABLE_MARK), 4.0f, true);
        }
        if (live.state == WidgetState::BLOCKED) {
            continue;
        }
        if (live.state == WidgetState::VALUE) {
            const bool warn = live.warning;
            any_warn = any_warn || warn;
            const float yt = ay1 - ins - c.snap_fraction(fraction(ch0, live.indicator), tl) * tl;
            c.seg(Part::COL_INDICATOR, i, cxm, ay1 - ins, cxm, yt, c.color(Part::COL_INDICATOR, warn), cw, cxm,
                  ay1 - ins, tl);
            if (i == hi) {
                const float t0 = ay0 - 6.0f;
                c.out.triangle(Part::HIGHEST_MARKER, 0, cxm, t0, cxm - g.marker.half_width_ratio * w,
                               t0 - g.marker.height_ratio * h, cxm + g.marker.half_width_ratio * w,
                               t0 - g.marker.height_ratio * h, c.color(Part::HIGHEST_MARKER));
            }
        }
        if (c.shows(gauge_styles::SHOW_NUMBERS)) {
            char number[4];
            if (live.state == WidgetState::VALUE) {
                std::snprintf(number, sizeof(number), "%u", static_cast<unsigned>(i + 1));
            } else {
                std::strcpy(number, "-");
            }
            c.label(Part::COL_NUMBER, i, cxm, y + g.numbers_by * h + ls * 0.36f, number, ls,
                    c.color(Part::COL_NUMBER, false, false, i != hi));
        }
    }
    const float span = ch0.maximum - ch0.minimum;
    if (ch0.has_warn_hi && span > 0.0f) {
        const float yw = ay1 - ins - fraction(ch0, ch0.warn_hi) * tl;
        c.out.line(Part::WARNING_LINE_HI, 0, ax0, yw, ax1, yw, c.color(Part::WARNING_LINE_HI), 3.0f, false, 8, 7);
    }
    if (ch0.has_warn_lo && span > 0.0f) {
        const float yw = ay1 - ins - fraction(ch0, ch0.warn_lo) * tl;
        c.out.line(Part::WARNING_LINE_LO, 0, ax0, yw, ax1, yw, c.color(Part::WARNING_LINE_LO), 3.0f, false, 8, 7);
    }
    if (all_blocked) {
        return;
    }
    const uint16_t vsz = c.value_px(g.value_h_of_height * h * s.palette.value_scale);
    if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_LABEL) && c.shows(gauge_styles::SHOW_LABEL)) {
        c.label(Part::LABEL, 0, x + g.label_x * w, y + g.header_by * h, ch0.label, ls, c.color(Part::LABEL), Anchor::START);
    }
    if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_VALUE)) {
        char text[16];
        std::strcpy(text, NO_DATA_TEXT);
        bool warn_hi = false;
        if (hi >= 0) {
            fmt(text, sizeof(text), hi_value, ch0.decimals);
            warn_hi = s.live[hi].warning;
        }
        c.value(Part::VALUE, 0, x + g.value_x * w, y + g.header_by * h - vsz * c.t.type.baseline_of_size, text,
                vsz, hi < 0, warn_hi, Anchor::END);
    }
    if (live_count > 1 && c.shows(gauge_styles::SHOW_SECONDARY)) {
        char text[24], num[16];
        fmt(num, sizeof(num), hi_value - lo_value, ch0.decimals);
        std::snprintf(text, sizeof(text), "SPREAD %s", num);
        c.label(Part::SECONDARY, 0, x + w / 2.0f, y + g.secondary_by * h + ls * 0.36f, text, ls, c.color(Part::SECONDARY));
    }
    if (any_warn) {
        c.edge_band(x + w / 2.0f, y + h / 2.0f, w < h ? w : h);
    }
}

// ---------------------------------------------------------------------------- gforce

void paint_gforce(Ctx& c) {
    const WidgetScene& s = c.s;
    const auto& g = c.t.gforce_geometry;
    const float S = s.w < s.h ? s.w : s.h;
    const float cx = s.x + s.w / 2.0f;
    const float top = s.y + (s.h - S) / 2.0f;
    const float cy = top + g.cy_ratio * S;
    const float k = g.g_radius_ratio * S;
    const uint16_t vsz = c.value_px(g.value_h_ratio * S * s.palette.value_scale);
    const float vy = top + g.value_cy * S;
    const WidgetState st = s.state;
    if (st == WidgetState::UNAVAILABLE) {
        c.slash(Part::UNAVAILABLE_MARK, cx, cy, S);
        return;
    }
    for (uint8_t i = 0; i < g.rings_g_count; i++) {
        c.out.arc(Part::RING, i, cx, cy, g.rings_g[i] * k, g.ring_width_px, 0.0f, 360.0f, c.color(Part::RING), false);
    }
    const float lim = g.rings_g_count > 0 ? g.rings_g[g.rings_g_count - 1] : 1.5f;
    const float rm = lim * k;
    c.out.line(Part::CROSS_H, 0, cx - rm, cy, cx + rm, cy, c.color(Part::CROSS_H), 2.5f, false);
    c.out.line(Part::CROSS_V, 0, cx, cy - rm, cx, cy + rm, c.color(Part::CROSS_V), 2.5f, false);
    if (st == WidgetState::BLOCKED) {
        return;
    }
    if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_PEAK) && c.shows(gauge_styles::SHOW_PEAK_ENVELOPE) && s.has_envelope) {
        bool any = false;
        for (std::size_t d = 0; d < gauge_ui::GFORCE_DIRECTIONS; d++) {
            any = any || s.envelope[d] > 0.0f;
        }
        if (any && c.out.begin_points()) {
            for (std::size_t d = 0; d < gauge_ui::GFORCE_DIRECTIONS; d++) {
                const float r = s.envelope[d] < lim ? s.envelope[d] : lim;
                const float a = deg(static_cast<float>(d) * 30.0f);
                c.out.add_point(cx + r * k * std::sin(a), cy - r * k * std::cos(a));
            }
            const auto& e = g.envelope;
            c.out.polyline(Part::PEAK_ENVELOPE, 0, c.color(Part::PEAK_ENVELOPE), e.width_px, false,
                           static_cast<uint8_t>(e.dash_px[0]), static_cast<uint8_t>(e.dash_px[1]), true);
        }
    }
    if (c.shows(gauge_styles::SHOW_RING_LABEL)) {
        c.label(Part::RING_LABEL, 0, cx + 10.0f, cy - k + 28.0f, "1g", GFORCE_RING_LABEL_PX,
                c.color(Part::RING_LABEL), Anchor::START);
    }
    char text[16];
    std::strcpy(text, NO_DATA_TEXT);
    if (st == WidgetState::VALUE) {
        const float vx = s.live[0].value;
        const float vyv = s.live[1].value;
        const float mag = std::hypot(vx, vyv);
        fmt(text, sizeof(text), mag, 2);
        const auto map = [&](float a, float b, float& px, float& py) {
            const float m = std::hypot(a, b);
            const float sc = m > 0.0f ? (lim / m < 1.0f ? lim / m : 1.0f) : 1.0f;
            px = cx + a * k * sc;
            py = cy - b * k * sc;
        };
        float xs[gauge_ui::GFORCE_TRAIL_MAX + 1];
        float ys[gauge_ui::GFORCE_TRAIL_MAX + 1];
        uint8_t n = 0;
        for (uint8_t i = 0; i < s.trail_count && n < gauge_ui::GFORCE_TRAIL_MAX; i++) {
            map(s.trail[i].x, s.trail[i].y, xs[n], ys[n]);
            n++;
        }
        float dx, dy;
        map(vx, vyv, dx, dy);
        if (n == 0 || std::hypot(xs[n - 1] - dx, ys[n - 1] - dy) > 0.01f) {
            xs[n] = dx;
            ys[n] = dy;
            n++;
        }
        const auto& tr = g.trail;
        for (uint8_t i = 0; i + 1 < n; i++) {
            const float wd = tr.width_min_px + (tr.width_max_px - tr.width_min_px) * i / static_cast<float>(n > 2 ? n - 2 : 1);
            c.out.line(Part::TRAIL, i, xs[i], ys[i], xs[i + 1], ys[i + 1], c.color(Part::TRAIL), wd, true);
        }
        c.out.disc(Part::DOT, 0, dx, dy, g.dot_r_ratio * S, c.color(Part::DOT));
        c.out.arc(Part::HALO, 0, dx, dy, g.halo_r_ratio * S, 2.5f, 0.0f, 360.0f, c.color(Part::HALO), false);
        if (mag > lim) {
            const float a = std::atan2(-vyv, vx) * 180.0f / PI_F;
            c.tri(Part::OVER_RANGE_CHEVRON, 0, cx, cy, a, rm + 0.06f * S, rm + 0.02f * S, 0.03f * S,
                  c.color(Part::OVER_RANGE_CHEVRON));
        }
    }
    if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_VALUE)) {
        const float baseline = vy + vsz * c.t.type.baseline_of_size;
        const lv_font_t* font = c.value_font(vsz);
        c.out.text(Part::VALUE, 0, cx - 8.0f, baseline, Anchor::MIDDLE, font,
                   c.color(Part::VALUE, false, st == WidgetState::NO_DATA), Ctx::drawn(font, text));
        if (st == WidgetState::VALUE) {
            c.label(Part::UNIT, 0, cx - 8.0f + std::strlen(text) * vsz * 0.31f + 6.0f, baseline, s.live[0].unit[0] ? s.live[0].unit : "g",
                    GFORCE_UNIT_PX, c.color(Part::UNIT), Anchor::START);
        }
    }
}

// ---------------------------------------------------------------------------- strip

void paint_strip(Ctx& c) {
    const WidgetScene& s = c.s;
    const auto& g = c.t.strip_geometry;
    const ChannelSpec& ch = s.spec[0];
    const ChannelLive& live = s.live[0];
    const float x = s.x, y = s.y, w = s.w, h = s.h;
    const float cx = x + w / 2.0f;
    const float m = w < h ? w : h;
    const float px0 = x + g.plot.x0 * w, px1 = x + g.plot.x1 * w, py0 = y + g.plot.y0 * h, py1 = y + g.plot.y1 * h;
    const uint16_t ls = c.label_px(0.062f * m);
    const uint16_t vsz = c.value_px(g.value_h_of_height * h * s.palette.value_scale);
    const auto sy = [&](float v) { return py1 - fraction(ch, v) * (py1 - py0); };
    const WidgetState st = live.state;
    const bool show_label = c.flag(gauge_ui::WIDGET_FLAG_SHOW_LABEL) && c.shows(gauge_styles::SHOW_LABEL);
    if (st == WidgetState::UNAVAILABLE) {
        c.slash(Part::UNAVAILABLE_MARK, cx, y + h / 2.0f, m);
        c.label(Part::LABEL, 0, cx, y + g.label_by * h, ch.label, ls, c.color(Part::LABEL));
        return;
    }
    const float og = origin_of(ch, false);
    const float lw = g.line_width_ratio * m > 3.0f ? g.line_width_ratio * m : 3.0f;
    const uint8_t n = s.strip_count;
    bool any = false;
    int newest = -1;
    int peak = -1;
    for (uint8_t i = 0; i < n; i++) {
        if (std::isfinite(s.strip[i])) {
            any = true;
            newest = i;
            if (peak < 0 || s.strip[i] > s.strip[peak]) {
                peak = i;
            }
        }
    }
    const auto sx = [&](int i) { return px0 + (px1 - px0) * static_cast<float>(i) / static_cast<float>(n > 1 ? n - 1 : 1); };
    if (st != WidgetState::BLOCKED && any) {
        if (g.plot_mode == gauge_styles::PlotMode::BARS) {
            // Every third sample, counted back from the newest so the newest is always a bar, from
            // the origin line and at least 3 px tall. A bar keeps its instance while the plot
            // scrolls, so a sample repaints each bar's change in height.
            const float bw = (px1 - px0) / g.samples * 2.0f;
            for (int i = (n - 1) % 3; i < n; i += 3) {
                if (!std::isfinite(s.strip[i])) {
                    continue;
                }
                const float v = sy(s.strip[i]);
                const float o = sy(og);
                c.out.rect(Part::PLOT_BARS, static_cast<uint8_t>(i), sx(i) - bw / 2.0f, v < o ? v : o, bw,
                           std::fabs(o - v) > 3.0f ? std::fabs(o - v) : 3.0f, c.color(Part::PLOT_BARS));
            }
        } else {
            if (g.plot_mode == gauge_styles::PlotMode::FILL && c.out.begin_points()) {
                for (uint8_t i = 0; i < n; i++) {
                    c.out.add_point(sx(i), std::isfinite(s.strip[i]) ? sy(s.strip[i]) : gauge_ui::NOT_A_VALUE);
                }
                c.out.polyfill(Part::PLOT_FILL, 0, sy(og), c.color(Part::PLOT_FILL));
            }
            if (g.plot_mode == gauge_styles::PlotMode::STEPS && c.out.begin_points()) {
                // gen.py's H x V y: each unbroken run held flat from every third sample to the
                // next, then stepped. The thirds count back from the run's newest sample, so the
                // line always reaches it.
                int i = 0;
                while (i < n) {
                    if (!std::isfinite(s.strip[i])) {
                        i++;
                        continue;
                    }
                    int end = i;
                    while (end + 1 < n && std::isfinite(s.strip[end + 1])) {
                        end++;
                    }
                    float held = sy(s.strip[i]);
                    c.out.add_point(sx(i), held);
                    const int first = (end - i) % 3 == 0 ? 3 : (end - i) % 3;
                    for (int k = i + first; k <= end; k += 3) {
                        c.out.add_point(sx(k), held);
                        held = sy(s.strip[k]);
                        c.out.add_point(sx(k), held);
                    }
                    if (end + 1 < n) {
                        c.out.add_point(sx(end), gauge_ui::NOT_A_VALUE);
                    }
                    i = end + 1;
                }
                c.out.polyline(Part::PLOT_LINE, 0, c.color(Part::PLOT_LINE), lw, true);
            } else if (c.out.begin_points()) {
                for (uint8_t i = 0; i < n; i++) {
                    c.out.add_point(sx(i), std::isfinite(s.strip[i]) ? sy(s.strip[i]) : gauge_ui::NOT_A_VALUE);
                }
                c.out.polyline(Part::PLOT_LINE, 0, c.color(Part::PLOT_LINE), lw, true);
            }
        }
        if (st == WidgetState::VALUE && newest == n - 1) {
            c.out.disc(Part::END_DOT, 0, sx(newest), sy(s.strip[newest]), g.end_dot_r_ratio * m,
                       c.color(Part::END_DOT, live.warning));
        }
        if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_PEAK) && peak >= 0) {
            const float px = sx(peak);
            const float pyv = sy(s.strip[peak]);
            c.out.triangle(Part::PEAK_MARKER, 0, px, pyv - 9.0f, px - 12.0f, pyv - 29.0f, px + 12.0f, pyv - 29.0f,
                           c.color(Part::PEAK_MARKER));
        }
    }
    const float span = ch.maximum - ch.minimum;
    const float qs[3] = {1.0f / 3.0f, 2.0f / 3.0f, 1.0f};
    for (uint8_t i = 0; i < 3; i++) {
        const float gv = ch.minimum + span * qs[i];
        if (std::fabs(gv - og) > 1e-6f) {
            c.out.line(Part::GRID, i, px0, sy(gv), px1, sy(gv), c.color(Part::GRID), 2.5f, false, 4, 7);
        }
    }
    if (ch.has_warn_hi) {
        c.out.line(Part::WARNING_LINE, 0, px0, sy(ch.warn_hi), px1, sy(ch.warn_hi), c.color(Part::WARNING_LINE), 3.0f, false, 8, 7);
    }
    c.out.line(Part::ORIGIN_LINE, 0, px0, sy(og), px1, sy(og), c.color(Part::ORIGIN_LINE), 2.5f, false);
    if (st == WidgetState::BLOCKED) {
        return;
    }
    const bool warn = st == WidgetState::VALUE && live.warning;
    char text[16];
    std::strcpy(text, NO_DATA_TEXT);
    if (st == WidgetState::VALUE) {
        fmt(text, sizeof(text), live.value, ch.decimals);
    }
    if (show_label) {
        c.label(Part::LABEL, 0, cx, y + g.label_by * h, ch.label, ls, c.color(Part::LABEL));
    }
    if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_VALUE)) {
        c.value(Part::VALUE, 0, cx, y + g.value_cy * h, text, vsz, st == WidgetState::NO_DATA, warn);
    }
    if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_PEAK) && any && c.shows(gauge_styles::SHOW_SECONDARY)) {
        char pk[24], num[16];
        const float held = std::isfinite(live.peak) ? live.peak : s.strip[peak];
        fmt(num, sizeof(num), held, ch.decimals);
        std::snprintf(pk, sizeof(pk), "PK %s", num);
        c.label(Part::SECONDARY, 0, cx, y + g.secondary_by * h + 12.0f, pk, c.t.type.label_px[0], c.color(Part::SECONDARY));
    }
    if (warn) {
        c.edge_band(cx, y + h / 2.0f, m);
    }
}

// ---------------------------------------------------------------------------- xy

void paint_xy(Ctx& c) {
    const WidgetScene& s = c.s;
    const auto& g = c.t.xy_geometry;
    const ChannelSpec& chx = s.spec[0];
    const ChannelSpec& chy = s.spec[1];
    const float x = s.x, y = s.y, w = s.w, h = s.h;
    const float cx = x + w / 2.0f;
    const float m = w < h ? w : h;
    const float px0 = x + g.plot.x0 * w, px1 = x + g.plot.x1 * w, py0 = y + g.plot.y0 * h, py1 = y + g.plot.y1 * h;
    const uint16_t ls = c.label_px(0.062f * m);
    const uint16_t vsz = c.value_px(g.value_h_of_height * h * s.palette.value_scale);
    const auto sx = [&](float v) { return px0 + fraction(chx, v) * (px1 - px0); };
    const auto sy = [&](float v) { return py1 - fraction(chy, v) * (py1 - py0); };
    const WidgetState st = s.state;
    if (st == WidgetState::UNAVAILABLE) {
        c.slash(Part::UNAVAILABLE_MARK, cx, y + h / 2.0f, m);
        c.label(Part::LABEL, 0, cx, y + g.label_by * h, chy.label, ls, c.color(Part::LABEL));
        return;
    }
    if (c.out.begin_points()) {
        c.out.add_point(px0, py0);
        c.out.add_point(px0, py1);
        c.out.add_point(px1, py1);
        c.out.polyline(Part::AXES, 0, c.color(Part::AXES), 2.5f, false);
    }
    if (st == WidgetState::BLOCKED) {
        return;
    }
    if (s.reference_count > 1 && c.out.begin_points()) {
        for (uint8_t i = 0; i < s.reference_count; i++) {
            c.out.add_point(sx(s.reference[i].x), sy(s.reference[i].y));
        }
        c.out.polyline(Part::REFERENCE_RUN, 0, c.color(Part::REFERENCE_RUN), g.reference_width_px, false,
                       static_cast<uint8_t>(g.reference_dash_px[0]), static_cast<uint8_t>(g.reference_dash_px[1]));
    }
    bool warn = false;
    char text[16];
    std::strcpy(text, NO_DATA_TEXT);
    if (st == WidgetState::VALUE) {
        const float vx = s.live[0].value;
        const float vyv = s.live[1].value;
        warn = s.live[1].warning;
        fmt(text, sizeof(text), vyv, chy.decimals);
        // The live trace: the filled bins in x order, the current point in its place, and a gap at
        // an empty bin. The current point's own bin is the current point.
        gauge_ui::Channel xc;
        xc.minimum = chx.minimum;
        xc.maximum = chx.maximum;
        const std::size_t own = gauge_ui::XyTrace::bin_of(xc, vx);
        if (s.has_trace && c.out.begin_points()) {
            bool placed = false;
            for (std::size_t bin = 0; bin < gauge_ui::XY_BINS; bin++) {
                const float bx = gauge_ui::XyTrace::bin_x(xc, bin);
                if (!placed && vx <= bx) {
                    c.out.add_point(sx(vx), sy(vyv));
                    placed = true;
                }
                if (bin == own) {
                    continue;
                }
                if (std::isfinite(s.trace[bin])) {
                    c.out.add_point(sx(bx), sy(s.trace[bin]));
                } else {
                    c.out.add_point(gauge_ui::NOT_A_VALUE, gauge_ui::NOT_A_VALUE);
                }
            }
            if (!placed) {
                c.out.add_point(sx(vx), sy(vyv));
            }
            const float lw = g.line_width_ratio * m > 3.0f ? g.line_width_ratio * m : 3.0f;
            c.out.polyline(Part::LIVE_TRACE, 0, c.color(Part::LIVE_TRACE), lw, true);
        }
        c.out.disc(Part::DOT, 0, sx(vx), sy(vyv), g.dot_r_ratio * m, c.color(Part::DOT, warn));
    }
    if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_LABEL) && c.shows(gauge_styles::SHOW_LABEL)) {
        c.label(Part::LABEL, 0, cx, y + g.label_by * h, chy.label, ls, c.color(Part::LABEL));
    }
    if (c.flag(gauge_ui::WIDGET_FLAG_SHOW_VALUE)) {
        c.value(Part::VALUE, 0, cx, y + g.value_cy * h, text, vsz, st == WidgetState::NO_DATA, warn);
    }
    if (c.shows(gauge_styles::SHOW_AXIS_LABELS)) {
        char lo[16], hi[16];
        fmt(lo, sizeof(lo), chx.minimum, chx.decimals);
        fmt(hi, sizeof(hi), chx.maximum, chx.decimals);
        c.label(Part::AXIS_MIN, 0, px0, y + g.axis_labels_by * h, lo, XY_AXIS_LABEL_PX, c.color(Part::AXIS_MIN), Anchor::START);
        c.label(Part::AXIS_MAX, 0, px1, y + g.axis_labels_by * h, hi, XY_AXIS_LABEL_PX, c.color(Part::AXIS_MAX), Anchor::END);
    }
    if (warn) {
        c.edge_band(cx, y + h / 2.0f, m);
    }
}

// The rank of a part in the kind's draw order; parts it does not list go last.
uint8_t rank(const KindTables& k, Part part) {
    for (uint8_t i = 0; i < k.draw_order_count; i++) {
        if (k.draw_order[i].part == part) {
            return i;
        }
    }
    return 0xFFu;
}

}  // namespace

uint16_t pick_step(const uint16_t* steps, uint8_t count, float target_px) {
    uint16_t best = 0;
    uint16_t smallest = 0;
    for (uint8_t i = 0; i < count; i++) {
        if (smallest == 0 || steps[i] < smallest) {
            smallest = steps[i];
        }
        if (static_cast<float>(steps[i]) <= target_px && steps[i] > best) {
            best = steps[i];
        }
    }
    return best == 0 ? smallest : best;
}

uint32_t shown_parts(const WidgetScene& scene) {
    if (scene.tables == nullptr) {
        return 0;
    }
    const KindTables& k = kind_tables(*scene.tables, scene.kind);
    if (k.size_step_count == 0) {
        return 0xFFFFFFFFu;
    }
    for (uint8_t i = 0; i < k.size_step_count; i++) {
        const gauge_styles::SizeStep& step = k.size_steps[i];
        const float measure = step.basis == gauge_styles::SizeBasis::HEIGHT ? scene.h : (scene.w < scene.h ? scene.w : scene.h);
        if (measure >= static_cast<float>(step.min_px)) {
            return step.show;
        }
    }
    return k.size_steps[k.size_step_count - 1].show;
}

void paint(const WidgetScene& scene, PrimList& out) {
    out.clear();
    if (scene.tables == nullptr) {
        return;
    }
    Ctx c(scene, out);
    switch (scene.kind) {
        case WidgetKind::DIAL: paint_dial(c); break;
        case WidgetKind::NUMBER: paint_number(c); break;
        case WidgetKind::BAR: paint_bar(c); break;
        case WidgetKind::LAMP: paint_lamp(c); break;
        case WidgetKind::DUAL: paint_dual(c); break;
        case WidgetKind::COLUMNS: paint_columns(c); break;
        case WidgetKind::GFORCE: paint_gforce(c); break;
        case WidgetKind::STRIP: paint_strip(c); break;
        case WidgetKind::XY: paint_xy(c); break;
    }
    // Into the kind's draw order (style.json), keeping the painter's order within a part.
    // Insertion sort: a list is short, and this keeps it stable with no allocation.
    const KindTables& k = c.k;
    Prim* prims = out.mutable_prims();
    const std::size_t n = out.count();
    for (std::size_t i = 1; i < n; i++) {
        Prim moving = prims[i];
        const uint8_t r = rank(k, moving.part);
        std::size_t j = i;
        while (j > 0 && rank(k, prims[j - 1].part) > r) {
            prims[j] = prims[j - 1];
            j--;
        }
        prims[j] = moving;
    }
}

void paint_degraded_badge(const StyleTables& tables, const ScenePalette& palette, PrimList& out) {
    const gauge_styles::DegradedBadge& b = tables.degraded_badge;
    out.disc(Part::VALUE, 200, b.cx, b.cy, b.r, palette.roles[static_cast<uint8_t>(b.fill)]);
    out.text(Part::VALUE, 201, b.cx, b.cy + b.mark_font_px * 0.36f, Anchor::MIDDLE,
             compiled_label_font(b.mark_font_px), palette.roles[static_cast<uint8_t>(b.mark_role)], b.mark);
}

void paint_built_in_notice(const StyleTables& tables, const ScenePalette& palette, PrimList& out) {
    const gauge_styles::BuiltInNotice& n = tables.built_in_notice;
    out.text(Part::LABEL, 202, n.cx, n.baseline_y, Anchor::MIDDLE, compiled_label_font(n.font_px),
             palette.roles[static_cast<uint8_t>(n.color)], n.text);
}

void paint_system(gauge_styles::SystemScreenId screen, uint32_t now_ms, const SystemTexts& texts,
                  float shift_x, float shift_y, PrimList& out) {
    out.clear();
    const gauge_styles::SystemScreen& sys = gauge_styles::SYSTEM_SCREENS[static_cast<uint8_t>(screen)];
    const auto col = [](gauge_styles::SystemColor c) {
        return gauge_styles::SYSTEM_COLORS[static_cast<uint8_t>(c)].rgb888;
    };
    // waiting_for_vehicle's dots light in turn, one step per 400 ms; dictionary_updating's arc
    // turns once per 1.2 s (system.json's motion).
    // The screen is drawn whole on its own background, in any style (docs/18 "States").
    out.rect(Part::TRACK, 250, shift_x, shift_y, 466.0f, 466.0f, col(gauge_styles::SystemColor::BACKGROUND));
    const uint32_t step = (now_ms / 400u) % 3u;
    const float turn = 360.0f * static_cast<float>(now_ms % 1200u) / 1200.0f;
    uint8_t dot = 0;
    for (uint8_t i = 0; i < sys.primitive_count; i++) {
        const gauge_styles::SystemPrimitive& p = sys.primitives[i];
        switch (p.type) {
            case gauge_styles::SystemPrimitiveType::RING: {
                const bool activity = std::strcmp(p.id, "activity") == 0;
                const float off = activity ? turn : 0.0f;
                out.arc(activity ? Part::INDICATOR : Part::TRACK, i, p.x0 + shift_x, p.y0 + shift_y, p.r, p.width,
                        p.a0 + off, p.a1 + off, col(p.color), false);
                break;
            }
            case gauge_styles::SystemPrimitiveType::DISC: {
                uint32_t c = col(p.color);
                if (std::strncmp(p.id, "dot_", 4) == 0) {
                    c = dot == step ? col(gauge_styles::SystemColor::FOREGROUND) : col(gauge_styles::SystemColor::TRACK);
                    dot++;
                }
                out.disc(Part::DOT, i, p.x0 + shift_x, p.y0 + shift_y, p.r, c);
                break;
            }
            case gauge_styles::SystemPrimitiveType::LINE:
                out.line(Part::DIVIDER, i, p.x0 + shift_x, p.y0 + shift_y, p.x1 + shift_x, p.y1 + shift_y, col(p.color),
                         p.width, false);
                break;
            case gauge_styles::SystemPrimitiveType::TEXT: {
                const char* text = p.text;
                if (screen == gauge_styles::SystemScreenId::DICTIONARY_UPDATING && texts.reason != nullptr) {
                    if (std::strcmp(p.id, "line1") == 0) {
                        text = texts.reason;
                    } else if (std::strcmp(p.id, "line2") == 0) {
                        text = "";
                    }
                }
                if (std::strcmp(p.id, "device_1") == 0 && texts.device_1 != nullptr) {
                    text = texts.device_1;
                } else if (std::strcmp(p.id, "device_2") == 0 && texts.device_2 != nullptr) {
                    text = texts.device_2;
                } else if (std::strcmp(p.id, "action") == 0 && texts.action != nullptr) {
                    text = texts.action;
                }
                out.text(Part::LABEL, i, p.x0 + shift_x, p.y0 + shift_y, Anchor::MIDDLE,
                         compiled_label_font(p.font_px), col(p.color), text);
                break;
            }
        }
    }
    if (texts.notice != nullptr && texts.notice[0] != '\0') {
        out.text(Part::SECONDARY, 0, 233.0f + shift_x, SYSTEM_NOTICE_BASELINE + shift_y, Anchor::MIDDLE,
                 compiled_label_font(SYSTEM_NOTICE_PX), col(gauge_styles::SystemColor::MUTED), texts.notice);
    }
}

}  // namespace gauge_render
}  // namespace obduck
