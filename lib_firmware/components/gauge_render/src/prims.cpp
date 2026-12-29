#include "prims.hpp"

#include "obduck/gauge_render/fonts.hpp"

#include <cmath>
#include <cstring>

namespace obduck {
namespace gauge_render {
namespace {

// Anti-aliasing reaches one pixel past a shape's edge; one more keeps rounding honest.
constexpr int32_t AA_MARGIN = 2;
// An arc is cut into row slices (where it runs up and down) and column slices (where it runs
// across), this many pixels each before they are joined, so a ring is repainted as thin slices of
// itself and not as boxes around it.
constexpr int32_t ARC_SLICE_PX = 4;

constexpr float PI_F = 3.14159265358979f;

int32_t floor_i(float v) {
    return static_cast<int32_t>(std::floor(v));
}
int32_t ceil_i(float v) {
    return static_cast<int32_t>(std::ceil(v));
}

lv_area_t join_area(const lv_area_t& a, const lv_area_t& b) {
    lv_area_t u;
    u.x1 = a.x1 < b.x1 ? a.x1 : b.x1;
    u.y1 = a.y1 < b.y1 ? a.y1 : b.y1;
    u.x2 = a.x2 > b.x2 ? a.x2 : b.x2;
    u.y2 = a.y2 > b.y2 ? a.y2 : b.y2;
    return u;
}

lv_area_t area_of(float x0, float y0, float x1, float y1) {
    lv_area_t a;
    a.x1 = floor_i(x0) - AA_MARGIN;
    a.y1 = floor_i(y0) - AA_MARGIN;
    a.x2 = ceil_i(x1) + AA_MARGIN;
    a.y2 = ceil_i(y1) + AA_MARGIN;
    return a;
}

struct Box {
    float x0 = 1e9f;
    float y0 = 1e9f;
    float x1 = -1e9f;
    float y1 = -1e9f;

    void add(float x, float y, float pad = 0.0f) {
        if (!std::isfinite(x) || !std::isfinite(y)) {
            return;
        }
        x0 = x - pad < x0 ? x - pad : x0;
        y0 = y - pad < y0 ? y - pad : y0;
        x1 = x + pad > x1 ? x + pad : x1;
        y1 = y + pad > y1 ? y + pad : y1;
    }
    bool empty() const {
        return x1 < x0;
    }
    lv_area_t area() const {
        if (empty()) {
            lv_area_t a = {0, 0, -1, -1};
            return a;
        }
        return area_of(x0, y0, x1, y1);
    }
};

// The box of an annular sector from a0 to a1 degrees, band r - w/2 to r + w/2, with round caps.
Box arc_box(float cx, float cy, float r, float w, float a0, float a1, bool round) {
    Box box;
    const float ri = r - w / 2.0f;
    const float ro = r + w / 2.0f;
    const auto add_angle = [&](float a) {
        const float t = a * PI_F / 180.0f;
        const float c = std::cos(t);
        const float s = std::sin(t);
        box.add(cx + ro * c, cy + ro * s);
        box.add(cx + (ri > 0.0f ? ri : 0.0f) * c, cy + (ri > 0.0f ? ri : 0.0f) * s);
    };
    if (a1 - a0 >= 359.99f) {
        box.add(cx - ro, cy - ro);
        box.add(cx + ro, cy + ro);
        return box;
    }
    add_angle(a0);
    add_angle(a1);
    // Every axis direction the sector crosses.
    const float first = std::ceil(a0 / 90.0f) * 90.0f;
    for (float a = first; a < a1; a += 90.0f) {
        add_angle(a);
    }
    if (round) {
        const float t0 = a0 * PI_F / 180.0f;
        const float t1 = a1 * PI_F / 180.0f;
        box.add(cx + r * std::cos(t0), cy + r * std::sin(t0), w / 2.0f);
        box.add(cx + r * std::cos(t1), cy + r * std::sin(t1), w / 2.0f);
    }
    return box;
}

bool same_float(float a, float b) {
    return a == b || (std::isnan(a) && std::isnan(b));
}

bool same_point(const PointF& a, const PointF& b) {
    return same_float(a.x, b.x) && same_float(a.y, b.y);
}

// Everything but the geometry that moves: a primitive whose style changed repaints whole.
bool same_style(const Prim& a, const Prim& b) {
    return a.type == b.type && a.part == b.part && a.instance == b.instance && a.round == b.round &&
           a.anchor == b.anchor && same_float(a.dash_on, b.dash_on) && same_float(a.dash_off, b.dash_off) &&
           same_float(a.dash_phase, b.dash_phase) && a.closed == b.closed && a.color == b.color &&
           a.font == b.font;
}

bool same_points(const PrimList& la, const Prim& a, const PrimList& lb, const Prim& b) {
    if (a.point_count != b.point_count) {
        return false;
    }
    for (uint16_t i = 0; i < a.point_count; i++) {
        if (!same_point(la.points()[a.first_point + i], lb.points()[b.first_point + i])) {
            return false;
        }
    }
    return true;
}

bool same_prim(const PrimList& la, const Prim& a, const PrimList& lb, const Prim& b) {
    if (!same_style(a, b)) {
        return false;
    }
    for (std::size_t i = 0; i < 6; i++) {
        if (!same_float(a.p[i], b.p[i])) {
            return false;
        }
    }
    if (std::strncmp(a.text, b.text, MAX_PRIM_TEXT) != 0) {
        return false;
    }
    return same_points(la, a, lb, b);
}

int64_t px_of(const lv_area_t& a) {
    return static_cast<int64_t>(a.x2 - a.x1 + 1) * static_cast<int64_t>(a.y2 - a.y1 + 1);
}

bool inside(const lv_area_t& a, const lv_area_t& outer) {
    return a.x1 >= outer.x1 && a.y1 >= outer.y1 && a.x2 <= outer.x2 && a.y2 <= outer.y2;
}

class AreaSink {
public:
    AreaSink(lv_area_t* areas, std::size_t capacity) : areas_(areas), capacity_(capacity) {
    }

    void add(const lv_area_t& area) {
        if (area.x2 < area.x1 || area.y2 < area.y1 || capacity_ == 0) {
            return;
        }
        for (std::size_t i = 0; i < count_;) {
            // Inside one already there: nothing new.
            if (inside(area, areas_[i])) {
                return;
            }
            // Holding one already there: that one goes.
            if (inside(areas_[i], area)) {
                areas_[i] = areas_[--count_];
                continue;
            }
            i++;
        }
        if (count_ < capacity_) {
            areas_[count_++] = area;
            return;
        }
        // Full: joined to the area it costs the fewest extra pixels to join it to.
        std::size_t best = 0;
        int64_t best_cost = INT64_MAX;
        for (std::size_t i = 0; i < count_; i++) {
            const int64_t cost = px_of(join_area(areas_[i], area)) - px_of(areas_[i]);
            if (cost < best_cost) {
                best_cost = cost;
                best = i;
            }
        }
        const lv_area_t joined = join_area(areas_[best], area);
        areas_[best] = areas_[--count_];
        add(joined);
    }

    void add_all(const PrimList& list, const Prim& prim);

    std::size_t count() const {
        return count_;
    }

private:
    lv_area_t* areas_;
    std::size_t capacity_;
    std::size_t count_ = 0;
};

// A run of slices along one side of an arc, joined while a joined box wastes no more than an area
// costs (AREA_COST_PX): far from the diagonals, a slice is the next one's neighbour and joins.
class SliceRun {
public:
    explicit SliceRun(AreaSink& sink) : sink_(sink) {
    }
    ~SliceRun() {
        end();
    }
    SliceRun(const SliceRun&) = delete;
    SliceRun& operator=(const SliceRun&) = delete;

    void add(const lv_area_t& slice) {
        if (slice.x2 < slice.x1 || slice.y2 < slice.y1) {
            end();
            return;
        }
        if (!open_) {
            run_ = slice;
            held_ = px_of(slice);
            open_ = true;
            return;
        }
        const lv_area_t joined = join_area(run_, slice);
        const int64_t slice_px = px_of(slice);
        if (px_of(joined) - held_ - slice_px <= static_cast<int64_t>(AREA_COST_PX)) {
            run_ = joined;
            held_ += slice_px;
            return;
        }
        sink_.add(run_);
        run_ = slice;
        held_ = slice_px;
    }

    void end() {
        if (open_) {
            sink_.add(run_);
        }
        open_ = false;
    }

private:
    AreaSink& sink_;
    lv_area_t run_ = {};
    int64_t held_ = 0;
    bool open_ = false;
};

float deg_of(float y, float x) {
    return std::atan2(y, x) * 180.0f / PI_F;
}

// Whether a slice can hold a point of the arc's angular span a0 .. a1 (degrees, a1 - a0 < 360):
// the angles its corners make with the centre bound every angle in it, unless it holds the
// centre.
bool slice_meets_span(const lv_area_t& a, float cx, float cy, float a0, float a1) {
    const float xs[2] = {static_cast<float>(a.x1) - cx, static_cast<float>(a.x2 + 1) - cx};
    const float ys[2] = {static_cast<float>(a.y1) - cy, static_cast<float>(a.y2 + 1) - cy};
    if (xs[0] <= 0.0f && xs[1] >= 0.0f && ys[0] <= 0.0f && ys[1] >= 0.0f) {
        return true;
    }
    const float base = deg_of(ys[0], xs[0]);
    float lo = 0.0f;
    float hi = 0.0f;
    for (int i = 0; i < 4; i++) {
        float d = deg_of(ys[i / 2], xs[i % 2]) - base;
        d = d > 180.0f ? d - 360.0f : (d <= -180.0f ? d + 360.0f : d);
        lo = d < lo ? d : lo;
        hi = d > hi ? d : hi;
    }
    float start = base + lo;
    const float shift = std::floor((start - a0) / 360.0f) * 360.0f;
    start -= shift;
    const float stop = base + hi - shift;
    return start <= a1 || stop >= a0 + 360.0f;
}

// The pixels an arc can touch from a0 to a1 degrees (a1 - a0 >= 360 is a full ring), band r - w/2
// to r + w/2, with round caps at its ends when `caps`: one box when the box wastes no more than an
// area costs, else slices of the ring. Rows where it runs up and down (within 45 degrees of 0 and
// 180), columns where it runs across, so no slice lies along the ring. A solid arc is measured on
// the ring canvas.cpp draws it on (arc_ring()), about its centre rounded to a whole pixel.
void add_arc(AreaSink& sink, float cx, float cy, float r, float w, float a0, float a1, bool caps, bool solid) {
    if (a1 < a0) {
        const float t = a0;
        a0 = a1;
        a1 = t;
    }
    if (solid) {
        const ArcRing ring = arc_ring(r, w);
        cx = std::round(cx);
        cy = std::round(cy);
        w = static_cast<float>(ring.width);
        r = static_cast<float>(ring.outer) - w / 2.0f;
    }
    const bool full = a1 - a0 >= 359.99f;
    const float margin = static_cast<float>(AA_MARGIN);
    const float ro = r + w / 2.0f + margin;
    const float ri = r - w / 2.0f - margin;
    const float cap = w / 2.0f + margin;
    // A square (butt) end is a radial edge, and its anti-aliasing reaches past the end's angle: the
    // span is widened by the margin, in degrees at the inner edge, where that is the most. The
    // canvas draws a solid arc's end within half a pixel of its angle, and its corners up to half
    // a pixel outside the ring, which the margin holds. A round end's cap box holds it.
    const float pad = caps ? 0.0f : (margin + 1.0f) / (ri > 1.0f ? ri : 1.0f) * 180.0f / PI_F;
    const bool padded_full = full || a1 - a0 + 2.0f * pad >= 359.99f;
    {
        const lv_area_t box = padded_full ? arc_box(cx, cy, r, w, a0, a0 + 360.0f, false).area()
                                          : arc_box(cx, cy, r, w, a0 - pad, a1 + pad, caps).area();
        const float span = (full ? 360.0f : a1 - a0) * PI_F / 180.0f;
        const float drawn = (span * r + (caps && !full ? w : 0.0f)) * (w + 2.0f * margin);
        // A short span, as an indicator end's step is, is its caps' box whatever the angle.
        if (span * r <= w / 2.0f || static_cast<float>(px_of(box)) <= drawn + static_cast<float>(AREA_COST_PX)) {
            sink.add(box);
            return;
        }
    }
    const float split = ro * 0.70710678f;
    const auto meets = [&](const lv_area_t& slice) {
        return padded_full || slice_meets_span(slice, cx, cy, a0 - pad, a1 + pad);
    };
    // Rows, each a left and a right slice.
    const int32_t row_first = floor_i(cy - split) & ~static_cast<int32_t>(1);
    int32_t row_last = row_first - 1;
    {
        SliceRun left(sink);
        SliceRun right(sink);
        for (int32_t y = row_first; static_cast<float>(y) <= cy + split; y += ARC_SLICE_PX) {
            const int32_t y2 = y + ARC_SLICE_PX - 1;
            row_last = y2;
            const float d0 = static_cast<float>(y) - cy;
            const float d1 = static_cast<float>(y2 + 1) - cy;
            const float near = (d0 <= 0.0f && d1 >= 0.0f) ? 0.0f : (std::fabs(d0) < std::fabs(d1) ? std::fabs(d0) : std::fabs(d1));
            const float far = std::fabs(d0) > std::fabs(d1) ? std::fabs(d0) : std::fabs(d1);
            if (near >= ro) {
                left.end();
                right.end();
                continue;
            }
            const float xo = std::sqrt(ro * ro - near * near);
            const float xi = (ri > 0.0f && far < ri) ? std::sqrt(ri * ri - far * far) : 0.0f;
            const lv_area_t l = {floor_i(cx - xo), y, ceil_i(cx - xi), y2};
            const lv_area_t rr = {floor_i(cx + xi), y, ceil_i(cx + xo), y2};
            if (meets(l)) {
                left.add(l);
            } else {
                left.end();
            }
            if (meets(rr)) {
                right.add(rr);
            } else {
                right.end();
            }
        }
    }
    // Columns, each a top and a bottom slice, outside the rows.
    {
        SliceRun top(sink);
        SliceRun bottom(sink);
        for (int32_t x = floor_i(cx - split) & ~static_cast<int32_t>(1); static_cast<float>(x) <= cx + split;
             x += ARC_SLICE_PX) {
            const int32_t x2 = x + ARC_SLICE_PX - 1;
            const float d0 = static_cast<float>(x) - cx;
            const float d1 = static_cast<float>(x2 + 1) - cx;
            const float near = (d0 <= 0.0f && d1 >= 0.0f) ? 0.0f : (std::fabs(d0) < std::fabs(d1) ? std::fabs(d0) : std::fabs(d1));
            const float far = std::fabs(d0) > std::fabs(d1) ? std::fabs(d0) : std::fabs(d1);
            if (near >= ro) {
                top.end();
                bottom.end();
                continue;
            }
            const float yo = std::sqrt(ro * ro - near * near);
            const float yi = (ri > 0.0f && far < ri) ? std::sqrt(ri * ri - far * far) : 0.0f;
            lv_area_t t = {x, floor_i(cy - yo), x2, ceil_i(cy - yi)};
            lv_area_t b = {x, floor_i(cy + yi), x2, ceil_i(cy + yo)};
            t.y2 = t.y2 < row_first - 1 ? t.y2 : row_first - 1;
            b.y1 = b.y1 > row_last + 1 ? b.y1 : row_last + 1;
            if (t.y2 >= t.y1 && meets(t)) {
                top.add(t);
            } else {
                top.end();
            }
            if (b.y2 >= b.y1 && meets(b)) {
                bottom.add(b);
            } else {
                bottom.end();
            }
        }
    }
    if (caps && !full) {
        const float ends[2] = {a0, a1};
        for (float a : ends) {
            const float t = a * PI_F / 180.0f;
            const float ex = cx + r * std::cos(t);
            const float ey = cy + r * std::sin(t);
            sink.add(area_of(ex - cap + margin, ey - cap + margin, ex + cap - margin, ey + cap - margin));
        }
    }
}

bool dashed(const Prim& p) {
    return p.dash_on > 0.0f && p.dash_off > 0.0f;
}

// How far past its ends a dashed arc's dashes can reach, in degrees: each is a straight line,
// whose ends and width LVGL takes to whole pixels (canvas.cpp).
float dash_reach_deg(const Prim& p) {
    return dashed(p) && p.p[2] > 0.0f ? static_cast<float>(AA_MARGIN) * 180.0f / (PI_F * p.p[2]) : 0.0f;
}

// An arc that drew `old` and now draws `p`, the same but for one end, its last (`end`) or its
// first: the span that end travelled.
void add_arc_span(AreaSink& sink, const Prim& old, const Prim& p, bool end) {
    const int k = end ? 5 : 4;
    float a0 = old.p[k] < p.p[k] ? old.p[k] : p.p[k];
    float a1 = old.p[k] < p.p[k] ? p.p[k] : old.p[k];
    if (dashed(p)) {
        // A dash the span cuts is drawn again whole, centred on what is left of it: so the span
        // grows to whole periods of the pattern, and every dash it touches is repainted.
        const float period = (p.dash_on + p.dash_off) * 180.0f / (PI_F * p.p[2]);
        a0 = p.dash_phase + std::floor((a0 - p.dash_phase) / period) * period - dash_reach_deg(p);
        a1 = p.dash_phase + std::ceil((a1 - p.dash_phase) / period) * period + dash_reach_deg(p);
        add_arc(sink, p.p[0], p.p[1], p.p[2], p.p[3], a0, a1, false, false);
        return;
    }
    // Caps only at the span's ends: they are where the old and the new end were.
    add_arc(sink, p.p[0], p.p[1], p.p[2], p.p[3], a0, a1, p.round, true);
    // And the end's piece, before and after (arc_pieces()): its edges with LVGL's middle are
    // drawn where both cover a pixel only in part, and they move with the end. An arc too short
    // for a middle is one piece, from its other end.
    const ArcPieces before = arc_pieces(old.p[2], old.p[3], old.p[4], old.p[5]);
    const ArcPieces after = arc_pieces(p.p[2], p.p[3], p.p[4], p.p[5]);
    if (end) {
        const float from_before = before.middle ? before.end_from : old.p[4];
        const float from_after = after.middle ? after.end_from : p.p[4];
        const float from = from_before < from_after ? from_before : from_after;
        if (from < a0) {
            add_arc(sink, p.p[0], p.p[1], p.p[2], p.p[3], from, a0, false, true);
        }
    } else {
        const float until_before = before.middle ? before.start_until : old.p[5];
        const float until_after = after.middle ? after.start_until : p.p[5];
        const float until = until_before > until_after ? until_before : until_after;
        if (until > a1) {
            add_arc(sink, p.p[0], p.p[1], p.p[2], p.p[3], a1, until, false, true);
        }
    }
}

// A line's pixels: its box, or for a long slanted line, slices across it, rows where it runs up
// and down and columns where it runs across. On each row (column), the stroke covers the centre
// line's point there, widened by half its width and the anti-aliasing margin over the sine of its
// slant; the round caps are inside that strip too.
void add_line(AreaSink& sink, float x0, float y0, float x1, float y1, float w) {
    Box whole;
    whole.add(x0, y0, w / 2.0f);
    whole.add(x1, y1, w / 2.0f);
    const lv_area_t box = whole.area();
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float length = std::hypot(dx, dy);
    const float reach = w / 2.0f + static_cast<float>(AA_MARGIN);
    const float drawn = (length + 2.0f * reach) * 2.0f * reach;
    if (length <= 0.0f || static_cast<float>(px_of(box)) <= drawn + static_cast<float>(AREA_COST_PX)) {
        sink.add(box);
        return;
    }
    // Along the line's longer axis: u is that axis, v the other.
    const bool rows = std::fabs(dy) >= std::fabs(dx);
    const float u0 = rows ? y0 : x0;
    const float u1 = rows ? y1 : x1;
    const float v0 = rows ? x0 : y0;
    const float v1 = rows ? x1 : y1;
    const float u_lo = (u0 < u1 ? u0 : u1) - reach;
    const float u_hi = (u0 > u1 ? u0 : u1) + reach;
    const float across = reach * length / std::fabs(u1 - u0);
    const float slope = (v1 - v0) / (u1 - u0);
    SliceRun run(sink);
    for (int32_t u = floor_i(u_lo) & ~static_cast<int32_t>(1); static_cast<float>(u) <= u_hi; u += ARC_SLICE_PX) {
        const int32_t u2 = u + ARC_SLICE_PX - 1;
        const float va = v0 + slope * (static_cast<float>(u) - u0);
        const float vb = v0 + slope * (static_cast<float>(u2 + 1) - u0);
        const int32_t lo = floor_i((va < vb ? va : vb) - across);
        const int32_t hi = ceil_i((va > vb ? va : vb) + across);
        const lv_area_t slice = rows ? lv_area_t{lo, u, hi, u2} : lv_area_t{u, lo, u2, hi};
        run.add(slice);
    }
}

// How far one convex polygon reaches across the axis v on the rows (columns) u_lo to u_hi: every
// edge clipped to those rows, its ends widened into `lo` and `hi`.
void polygon_reach(const PointF* pts, uint16_t n, bool rows, float u_lo, float u_hi, float& lo, float& hi) {
    for (uint16_t i = 0; i < n; i++) {
        const PointF& a = pts[i];
        const PointF& b = pts[(i + 1) % n];
        const float ua = rows ? a.y : a.x;
        const float ub = rows ? b.y : b.x;
        const float va = rows ? a.x : a.y;
        const float vb = rows ? b.x : b.y;
        const float e_lo = ua < ub ? ua : ub;
        const float e_hi = ua > ub ? ua : ub;
        if (e_hi < u_lo || e_lo > u_hi) {
            continue;
        }
        // An edge across the axis is all inside; any other, from where it enters to where it
        // leaves.
        const float c_lo = ua == ub ? ua : (e_lo > u_lo ? e_lo : u_lo);
        const float c_hi = ua == ub ? ua : (e_hi < u_hi ? e_hi : u_hi);
        const float v_lo = ua == ub ? va : va + (vb - va) * (c_lo - ua) / (ub - ua);
        const float v_hi = ua == ub ? vb : va + (vb - va) * (c_hi - ua) / (ub - ua);
        lo = v_lo < lo ? v_lo : lo;
        lo = v_hi < lo ? v_hi : lo;
        hi = v_lo > hi ? v_lo : hi;
        hi = v_hi > hi ? v_hi : hi;
    }
}

// The pixels of one or two convex polygons (a needle where it was and where it is): their box, or
// for a long slanted needle, slices across them as for a line, each as wide as the polygons
// reach on its rows (columns) and the anti-aliasing margin beyond.
void add_polygons(AreaSink& sink, const PointF* const* polys, const uint16_t* counts, int poly_count) {
    Box whole;
    float drawn = 0.0f;
    for (int k = 0; k < poly_count; k++) {
        const PointF* pts = polys[k];
        const uint16_t n = counts[k];
        float area2 = 0.0f;
        float perimeter = 0.0f;
        for (uint16_t i = 0; i < n; i++) {
            const PointF& a = pts[i];
            const PointF& b = pts[(i + 1) % n];
            whole.add(a.x, a.y);
            area2 += a.x * b.y - b.x * a.y;
            perimeter += std::hypot(b.x - a.x, b.y - a.y);
        }
        drawn += std::fabs(area2) / 2.0f + perimeter * static_cast<float>(AA_MARGIN);
    }
    if (whole.empty()) {
        return;
    }
    const lv_area_t box = whole.area();
    if (static_cast<float>(px_of(box)) <= drawn + static_cast<float>(AREA_COST_PX)) {
        sink.add(box);
        return;
    }
    // Along the longer side of their box: u that axis, v the other.
    const bool rows = whole.y1 - whole.y0 >= whole.x1 - whole.x0;
    const float margin = static_cast<float>(AA_MARGIN);
    const float u_lo = (rows ? whole.y0 : whole.x0) - margin;
    const float u_hi = (rows ? whole.y1 : whole.x1) + margin;
    SliceRun run(sink);
    for (int32_t u = floor_i(u_lo) & ~static_cast<int32_t>(1); static_cast<float>(u) <= u_hi; u += ARC_SLICE_PX) {
        const int32_t u2 = u + ARC_SLICE_PX - 1;
        float lo = 1e9f;
        float hi = -1e9f;
        for (int k = 0; k < poly_count; k++) {
            polygon_reach(polys[k], counts[k], rows, static_cast<float>(u) - margin,
                          static_cast<float>(u2 + 1) + margin, lo, hi);
        }
        if (hi < lo) {
            run.end();
            continue;
        }
        const int32_t v1 = floor_i(lo) - AA_MARGIN;
        const int32_t v2 = ceil_i(hi) + AA_MARGIN;
        run.add(rows ? lv_area_t{v1, u, v2, u2} : lv_area_t{u, v1, u2, v2});
    }
}

// A rounded rectangle's outline: four strips, each corner's curve inside the top and bottom
// strips.
void add_rect_border(AreaSink& sink, const Prim& p) {
    const float half = p.p[5] / 2.0f;
    const float x0 = p.p[0] - half;
    const float y0 = p.p[1] - half;
    const float x1 = p.p[0] + p.p[2] + half;
    const float y1 = p.p[1] + p.p[3] + half;
    const float corner = p.p[4] + half;
    const float band = corner > p.p[5] ? corner : p.p[5];
    if (2.0f * band >= y1 - y0 || 2.0f * p.p[5] >= x1 - x0) {
        sink.add(p.bbox);
        return;
    }
    sink.add(area_of(x0, y0, x1, y0 + band));
    sink.add(area_of(x0, y1 - band, x1, y1));
    sink.add(area_of(x0, y0 + band, x0 + p.p[5], y1 - band));
    sink.add(area_of(x1 - p.p[5], y0 + band, x1, y1 - band));
}

// The next code point of UTF-8 `text` at `at`, advancing it; 0 at the end. Labels carry the degree
// sign; a value face's no-data form, private-use code points (fonts.hpp).
uint32_t next_letter(const char* text, std::size_t& at) {
    const uint8_t c = static_cast<uint8_t>(text[at]);
    if (c == 0) {
        return 0;
    }
    std::size_t length = 1;
    uint32_t letter = c;
    if ((c & 0xE0u) == 0xC0u) {
        length = 2;
        letter = c & 0x1Fu;
    } else if ((c & 0xF0u) == 0xE0u) {
        length = 3;
        letter = c & 0x0Fu;
    } else if ((c & 0xF8u) == 0xF0u) {
        length = 4;
        letter = c & 0x07u;
    }
    for (std::size_t i = 1; i < length; i++) {
        const uint8_t more = static_cast<uint8_t>(text[at + i]);
        if ((more & 0xC0u) != 0x80u) {
            at += i;
            return 0xFFFDu;
        }
        letter = (letter << 6) | (more & 0x3Fu);
    }
    at += length;
    return letter;
}

// A text primitive's glyphs, one at a time, where LVGL's label draw puts them: each glyph's pen
// position and the pixels it can touch, its ink box joined with its advance and clipped to the
// label's draw area (canvas.cpp's draw_text()).
class GlyphWalk {
public:
    explicit GlyphWalk(const Prim& p) : font_(p.font), text_(p.text) {
        text_origin(p, pen_, top_, bottom_);
        left_ = pen_;
        right_ = pen_ + text_width(font_, text_) + 4;
        letter_ = next_letter(text_, at_);
    }

    bool next(uint32_t& letter, int32_t& pen, lv_area_t& box) {
        if (letter_ == 0) {
            return false;
        }
        const uint32_t following = next_letter(text_, at_);
        lv_font_glyph_dsc_t g;
        std::memset(&g, 0, sizeof(g));
        const bool found = lv_font_get_glyph_dsc(font_, &g, letter_, following);
        letter = letter_;
        pen = pen_;
        if (found) {
            const int32_t ink_x1 = pen_ + g.ofs_x;
            const int32_t ink_x2 = ink_x1 + static_cast<int32_t>(g.box_w) - 1;
            box.x1 = ink_x1 < pen_ ? ink_x1 : pen_;
            box.x2 = ink_x2 > pen_ + g.adv_w - 1 ? ink_x2 : pen_ + g.adv_w - 1;
        } else {
            // Not in the font: whatever LVGL draws for it, it is inside the rest of the line.
            box.x1 = pen_;
            box.x2 = right_;
        }
        box.x1 = box.x1 < left_ ? left_ : box.x1;
        box.x2 = box.x2 > right_ ? right_ : box.x2;
        box.y1 = top_;
        box.y2 = bottom_;
        pen_ += g.adv_w;
        letter_ = following;
        return true;
    }

private:
    const lv_font_t* font_;
    const char* text_;
    std::size_t at_ = 0;
    uint32_t letter_ = 0;
    int32_t pen_ = 0;
    int32_t top_ = 0;
    int32_t left_ = 0;
    int32_t right_ = 0;
    int32_t bottom_ = 0;
};

lv_area_t widen(lv_area_t a, int32_t by) {
    a.x1 -= by;
    a.y1 -= by;
    a.x2 += by;
    a.y2 += by;
    return a;
}

// Glyph boxes are exact (LVGL's own placement); one pixel more is margin, never needed.
constexpr int32_t GLYPH_MARGIN = 1;

// The glyphs of `a` and `b` that differ: a glyph drawn at the same pen position in both is the
// same pixels. Both walks run left to right, so they are merged by pen position. With `sink`
// null, only measures: the changed cells' total area, and the box around them all.
void changed_glyphs(const Prim& a, const Prim& b, AreaSink* sink, int64_t& cells_px, lv_area_t& around) {
    GlyphWalk wa(a);
    GlyphWalk wb(b);
    uint32_t la = 0, lb = 0;
    int32_t pa = 0, pb = 0;
    lv_area_t ba = {}, bb = {};
    bool have_a = wa.next(la, pa, ba);
    bool have_b = wb.next(lb, pb, bb);
    cells_px = 0;
    around = {0, 0, -1, -1};
    const auto changed = [&](const lv_area_t& cell) {
        const lv_area_t c = widen(cell, GLYPH_MARGIN);
        cells_px += px_of(c);
        around = around.x2 < around.x1 ? c : join_area(around, c);
        if (sink != nullptr) {
            sink->add(c);
        }
    };
    while (have_a || have_b) {
        if (have_a && have_b && pa == pb) {
            if (la != lb) {
                changed(join_area(ba, bb));
            }
            have_a = wa.next(la, pa, ba);
            have_b = wb.next(lb, pb, bb);
        } else if (!have_b || (have_a && pa < pb)) {
            changed(ba);
            have_a = wa.next(la, pa, ba);
        } else {
            changed(bb);
            have_b = wb.next(lb, pb, bb);
        }
    }
}

// A text whose font, colour, anchor and position are the same, and whose characters are not: only
// the glyph cells that changed, so 88.8 to 88.9 is one cell. When the text's width changed, a
// centred text's glyphs all moved, and their cells overlap: then the one box around them, which is
// the old and the new text.
void add_changed_glyphs(AreaSink& sink, const Prim& a, const Prim& b) {
    int64_t cells_px = 0;
    lv_area_t around = {};
    changed_glyphs(a, b, nullptr, cells_px, around);
    if (around.x2 < around.x1) {
        return;
    }
    if (px_of(around) <= cells_px) {
        sink.add(around);
        return;
    }
    changed_glyphs(a, b, &sink, cells_px, around);
}

lv_area_t segment_area(const PrimList& list, const Prim& p, uint16_t i, uint16_t j) {
    const PointF& a = list.points()[p.first_point + i];
    const PointF& b = list.points()[p.first_point + j];
    Box box;
    const float pad = p.type == PrimType::POLYLINE ? p.p[0] / 2.0f : 0.0f;
    box.add(a.x, a.y, pad);
    box.add(b.x, b.y, pad);
    if (p.type == PrimType::POLYFILL) {
        box.add(a.x, p.p[0]);
        box.add(b.x, p.p[0]);
    }
    return box.area();
}

bool finite_point(const PointF& p) {
    return std::isfinite(p.x) && std::isfinite(p.y);
}

void add_changed_segments(AreaSink& sink, const PrimList& la, const Prim& a, const PrimList& lb,
                          const Prim& b) {
    const uint16_t n = a.point_count;
    const uint16_t segments = (a.closed && n > 2) ? n : static_cast<uint16_t>(n > 0 ? n - 1 : 0);
    for (uint16_t s = 0; s < segments; s++) {
        const uint16_t i = s;
        const uint16_t j = static_cast<uint16_t>((s + 1) % n);
        const PointF& ai = la.points()[a.first_point + i];
        const PointF& aj = la.points()[a.first_point + j];
        const PointF& bi = lb.points()[b.first_point + i];
        const PointF& bj = lb.points()[b.first_point + j];
        if (same_point(ai, bi) && same_point(aj, bj)) {
            continue;
        }
        if (b.type == PrimType::POLYFILL && finite_point(ai) && finite_point(aj) && finite_point(bi) &&
            finite_point(bj) && ai.x == bi.x && aj.x == bj.x) {
            // The fill under a curve that moved changes only between the old and the new curve.
            Box box;
            box.add(ai.x, ai.y);
            box.add(aj.x, aj.y);
            box.add(bi.x, bi.y);
            box.add(bj.x, bj.y);
            sink.add(box.area());
            continue;
        }
        const lv_area_t old_area = segment_area(la, a, i, j);
        const lv_area_t new_area = segment_area(lb, b, i, j);
        const lv_area_t joined = join_area(old_area, new_area);
        if (px_of(joined) <= px_of(old_area) + px_of(new_area)) {
            sink.add(joined);
        } else {
            sink.add(old_area);
            sink.add(new_area);
        }
    }
}

// Every area a primitive covers.
void add_prim(AreaSink& sink, const PrimList& list, const Prim& prim) {
    switch (prim.type) {
        case PrimType::ARC: {
            const float span = prim.p[5] - prim.p[4];
            const float reach = span >= 360.0f ? 0.0f : dash_reach_deg(prim);
            add_arc(sink, prim.p[0], prim.p[1], prim.p[2], prim.p[3], prim.p[4] - reach,
                    span >= 360.0f ? prim.p[4] + 360.0f : prim.p[5] + reach, prim.round, !dashed(prim));
            return;
        }
        case PrimType::LINE:
            add_line(sink, prim.p[0], prim.p[1], prim.p[2], prim.p[3], prim.p[4]);
            return;
        case PrimType::RECT_BORDER:
            add_rect_border(sink, prim);
            return;
        case PrimType::POLYLINE:
        case PrimType::POLYFILL:
            if (prim.point_count > 2) {
                const uint16_t n = prim.point_count;
                const uint16_t segments = (prim.closed && n > 2) ? n : static_cast<uint16_t>(n - 1);
                for (uint16_t s = 0; s < segments; s++) {
                    sink.add(segment_area(list, prim, s, static_cast<uint16_t>((s + 1) % n)));
                }
                return;
            }
            break;
        case PrimType::DISC:
            // A ring as wide as the disc's radius, whose slices are the disc's rows and columns
            // when it is large (a full-face lamp), its box when it is small.
            add_arc(sink, prim.p[0], prim.p[1], prim.p[2] / 2.0f, prim.p[2], 0.0f, 360.0f, false, false);
            return;
        case PrimType::POLYGON: {
            const PointF* pts = list.points() + prim.first_point;
            add_polygons(sink, &pts, &prim.point_count, 1);
            return;
        }
        case PrimType::TRIANGLE:
        case PrimType::RECT:
        case PrimType::TEXT:
            break;
    }
    sink.add(prim.bbox);
}

void AreaSink::add_all(const PrimList& list, const Prim& prim) {
    add_prim(*this, list, prim);
}

}  // namespace

ArcRing arc_ring(float r, float w) {
    ArcRing ring;
    ring.outer = static_cast<int32_t>(std::lround(r + w / 2.0f));
    ring.width = static_cast<int32_t>(std::lround(w));
    ring.width = ring.width < 1 ? 1 : ring.width;
    ring.width = ring.width > ring.outer ? ring.outer : ring.width;
    return ring;
}

ArcPieces arc_pieces(float r, float w, float a0, float a1) {
    const ArcRing ring = arc_ring(r, w);
    // The overlap is measured where a degree is shortest, at the inner edge; at half the outer
    // radius for a ring so thick that its inner edge nears the centre, where a piece that long
    // would bend away from the ring.
    const float inner = static_cast<float>(ring.outer - ring.width);
    const float half = static_cast<float>(ring.outer) / 2.0f;
    const float at = inner > half ? inner : (half > 1.0f ? half : 1.0f);
    const float overlap = ARC_PIECE_OVERLAP_PX / at * 180.0f / PI_F;
    ArcPieces k;
    k.from_deg = static_cast<int32_t>(std::ceil(a0 + overlap));
    k.to_deg = static_cast<int32_t>(std::floor(a1 - overlap));
    k.middle = k.to_deg - k.from_deg >= 1;
    if (k.middle) {
        k.start_until = static_cast<float>(k.from_deg) + overlap;
        k.end_from = static_cast<float>(k.to_deg) - overlap;
    } else {
        k.start_until = a1;
        k.end_from = a0;
    }
    return k;
}

void text_origin(const Prim& prim, int32_t& left, int32_t& top, int32_t& bottom) {
    const float width = static_cast<float>(text_width(prim.font, prim.text));
    const float x = prim.p[0];
    const float l = prim.anchor == Anchor::MIDDLE ? x - width / 2.0f : (prim.anchor == Anchor::END ? x - width : x);
    left = static_cast<int32_t>(std::lround(l));
    const TextInk ink = text_ink(prim.font);
    const int32_t baseline = static_cast<int32_t>(std::lround(prim.p[1]));
    top = baseline - ink.above;
    bottom = baseline + ink.below - 1;
}

int32_t text_width(const lv_font_t* font, const char* text) {
    if (font == nullptr || text == nullptr || text[0] == '\0') {
        return 0;
    }
    lv_point_t size;
    lv_text_get_size(&size, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return size.x;
}

void PrimList::clear() {
    count_ = 0;
    point_count_ = 0;
    run_start_ = 0;
    overflowed_ = false;
}

Prim* PrimList::push(PrimType type, Part part, uint8_t instance, uint32_t color) {
    if (count_ >= MAX_PRIMS) {
        overflowed_ = true;
        return nullptr;
    }
    Prim& prim = prims_[count_++];
    prim = Prim();
    prim.type = type;
    prim.part = part;
    prim.instance = instance;
    prim.color = color;
    return &prim;
}

void PrimList::arc(Part part, uint8_t instance, float cx, float cy, float r, float w, float a0,
                   float a1, uint32_t color, bool round) {
    push_arc(part, instance, cx, cy, r, w, a0, a1, color, round);
}

Prim* PrimList::push_arc(Part part, uint8_t instance, float cx, float cy, float r, float w, float a0,
                         float a1, uint32_t color, bool round) {
    Prim* p = push(PrimType::ARC, part, instance, color);
    if (p == nullptr) {
        return nullptr;
    }
    p->p[0] = cx;
    p->p[1] = cy;
    p->p[2] = r;
    p->p[3] = w;
    p->p[4] = a0;
    p->p[5] = a1;
    p->round = round;
    // And the ring a solid arc is drawn on, about its centre rounded to a whole pixel (arc_ring()).
    const ArcRing ring = arc_ring(r, w);
    const float ring_w = static_cast<float>(ring.width);
    p->bbox = join_area(arc_box(cx, cy, r, w, a0, a1, round).area(),
                        arc_box(std::round(cx), std::round(cy), static_cast<float>(ring.outer) - ring_w / 2.0f, ring_w,
                                a0, a1, round).area());
    return p;
}

void PrimList::dashed_arc(Part part, uint8_t instance, float cx, float cy, float r, float w, float a0,
                          float a1, uint32_t color, float on, float off, float phase_deg) {
    Prim* p = push_arc(part, instance, cx, cy, r, w, a0, a1, color, false);
    if (p == nullptr) {
        return;
    }
    p->dash_on = on;
    p->dash_off = off;
    p->dash_phase = phase_deg;
}

void PrimList::line(Part part, uint8_t instance, float x0, float y0, float x1, float y1,
                    uint32_t color, float w, bool round, float dash_on, float dash_off) {
    push_line(part, instance, x0, y0, x1, y1, color, w, round, dash_on, dash_off);
}

Prim* PrimList::push_line(Part part, uint8_t instance, float x0, float y0, float x1, float y1,
                          uint32_t color, float w, bool round, float dash_on, float dash_off) {
    Prim* p = push(PrimType::LINE, part, instance, color);
    if (p == nullptr) {
        return nullptr;
    }
    p->p[0] = x0;
    p->p[1] = y0;
    p->p[2] = x1;
    p->p[3] = y1;
    p->p[4] = w;
    p->round = round;
    p->dash_on = dash_on;
    p->dash_off = dash_off;
    const float length = std::hypot(x1 - x0, y1 - y0);
    p->dash_phase = length > 0.0f ? (x0 * (x1 - x0) + y0 * (y1 - y0)) / length : 0.0f;
    Box box;
    box.add(x0, y0, w / 2.0f);
    box.add(x1, y1, w / 2.0f);
    p->bbox = box.area();
    return p;
}

void PrimList::dashed_line(Part part, uint8_t instance, float x0, float y0, float x1, float y1,
                           uint32_t color, float w, float on, float off, float ox, float oy) {
    Prim* p = push_line(part, instance, x0, y0, x1, y1, color, w, false, on, off);
    if (p == nullptr) {
        return;
    }
    const float length = std::hypot(x1 - x0, y1 - y0);
    p->dash_phase = length > 0.0f ? (ox * (x1 - x0) + oy * (y1 - y0)) / length : 0.0f;
}

void PrimList::triangle(Part part, uint8_t instance, float x0, float y0, float x1, float y1,
                        float x2, float y2, uint32_t color) {
    Prim* p = push(PrimType::TRIANGLE, part, instance, color);
    if (p == nullptr) {
        return;
    }
    p->p[0] = x0;
    p->p[1] = y0;
    p->p[2] = x1;
    p->p[3] = y1;
    p->p[4] = x2;
    p->p[5] = y2;
    Box box;
    box.add(x0, y0);
    box.add(x1, y1);
    box.add(x2, y2);
    p->bbox = box.area();
}

void PrimList::disc(Part part, uint8_t instance, float cx, float cy, float r, uint32_t color) {
    Prim* p = push(PrimType::DISC, part, instance, color);
    if (p == nullptr) {
        return;
    }
    p->p[0] = cx;
    p->p[1] = cy;
    p->p[2] = r;
    p->bbox = area_of(cx - r, cy - r, cx + r, cy + r);
}

void PrimList::rect(Part part, uint8_t instance, float x, float y, float w, float h, uint32_t color) {
    Prim* p = push(PrimType::RECT, part, instance, color);
    if (p == nullptr) {
        return;
    }
    p->p[0] = x;
    p->p[1] = y;
    p->p[2] = w;
    p->p[3] = h;
    p->bbox = area_of(x, y, x + w, y + h);
}

void PrimList::rect_border(Part part, uint8_t instance, float x, float y, float w, float h,
                           float radius, float width, uint32_t color) {
    Prim* p = push(PrimType::RECT_BORDER, part, instance, color);
    if (p == nullptr) {
        return;
    }
    p->p[0] = x;
    p->p[1] = y;
    p->p[2] = w;
    p->p[3] = h;
    p->p[4] = radius;
    p->p[5] = width;
    p->bbox = area_of(x - width / 2.0f, y - width / 2.0f, x + w + width / 2.0f, y + h + width / 2.0f);
}

void PrimList::text(Part part, uint8_t instance, float x, float baseline, Anchor anchor,
                    const lv_font_t* font, uint32_t color, const char* text) {
    if (font == nullptr || text == nullptr || text[0] == '\0') {
        return;
    }
    Prim* p = push(PrimType::TEXT, part, instance, color);
    if (p == nullptr) {
        return;
    }
    p->p[0] = x;
    p->p[1] = baseline;
    p->anchor = anchor;
    p->font = font;
    std::strncpy(p->text, text, MAX_PRIM_TEXT - 1);
    p->text[MAX_PRIM_TEXT - 1] = '\0';
    // Every pixel a glyph can touch, as LVGL places them.
    GlyphWalk walk(*p);
    uint32_t letter = 0;
    int32_t pen = 0;
    lv_area_t box = {};
    lv_area_t all = {0, 0, -1, -1};
    while (walk.next(letter, pen, box)) {
        all = all.x2 < all.x1 ? box : join_area(all, box);
    }
    p->bbox = all.x2 < all.x1 ? all : widen(all, GLYPH_MARGIN);
}

bool PrimList::begin_points() {
    run_start_ = point_count_;
    return point_count_ < MAX_POINTS;
}

void PrimList::add_point(float x, float y) {
    if (point_count_ >= MAX_POINTS) {
        overflowed_ = true;
        return;
    }
    points_[point_count_].x = x;
    points_[point_count_].y = y;
    point_count_++;
}

void PrimList::polyline(Part part, uint8_t instance, uint32_t color, float width, bool round,
                        float dash_on, float dash_off, bool closed) {
    const uint16_t first = run_start_;
    const uint16_t count = static_cast<uint16_t>(point_count_ - run_start_);
    run_start_ = point_count_;
    if (count < 2) {
        return;
    }
    Prim* p = push(PrimType::POLYLINE, part, instance, color);
    if (p == nullptr) {
        return;
    }
    p->p[0] = width;
    p->round = round;
    p->dash_on = dash_on;
    p->dash_off = dash_off;
    p->closed = closed;
    p->first_point = first;
    p->point_count = count;
    Box box;
    for (uint16_t i = 0; i < count; i++) {
        box.add(points_[first + i].x, points_[first + i].y, width / 2.0f);
    }
    p->bbox = box.area();
}

void PrimList::polyfill(Part part, uint8_t instance, float base_y, uint32_t color) {
    const uint16_t first = run_start_;
    const uint16_t count = static_cast<uint16_t>(point_count_ - run_start_);
    run_start_ = point_count_;
    if (count < 2) {
        return;
    }
    Prim* p = push(PrimType::POLYFILL, part, instance, color);
    if (p == nullptr) {
        return;
    }
    p->p[0] = base_y;
    p->first_point = first;
    p->point_count = count;
    Box box;
    for (uint16_t i = 0; i < count; i++) {
        box.add(points_[first + i].x, points_[first + i].y);
        box.add(points_[first + i].x, base_y);
    }
    p->bbox = box.area();
}

void PrimList::polygon(Part part, uint8_t instance, uint32_t color) {
    const uint16_t first = run_start_;
    const uint16_t count = static_cast<uint16_t>(point_count_ - run_start_);
    run_start_ = point_count_;
    if (count < 3) {
        return;
    }
    Prim* p = push(PrimType::POLYGON, part, instance, color);
    if (p == nullptr) {
        return;
    }
    p->first_point = first;
    p->point_count = count;
    Box box;
    for (uint16_t i = 0; i < count; i++) {
        box.add(points_[first + i].x, points_[first + i].y);
    }
    p->bbox = box.area();
}

std::size_t prim_areas(const PrimList& list, const Prim& prim, lv_area_t* areas,
                       std::size_t capacity) {
    AreaSink sink(areas, capacity);
    add_prim(sink, list, prim);
    return sink.count();
}

std::size_t diff(const PrimList& before, const PrimList& after, lv_area_t* areas,
                 std::size_t capacity) {
    AreaSink sink(areas, capacity);
    bool matched[MAX_PRIMS] = {};
    for (std::size_t n = 0; n < after.count(); n++) {
        const Prim& b = after.at(n);
        const Prim* a = nullptr;
        for (std::size_t o = 0; o < before.count(); o++) {
            const Prim& candidate = before.at(o);
            if (!matched[o] && candidate.type == b.type && candidate.part == b.part &&
                candidate.instance == b.instance) {
                matched[o] = true;
                a = &candidate;
                break;
            }
        }
        if (a == nullptr) {
            sink.add_all(after, b);
            continue;
        }
        if (same_prim(before, *a, after, b)) {
            continue;
        }
        // A solid full ring is LVGL's alone, without the end pieces of any other arc (canvas.cpp),
        // so an arc that is one before or after is repainted whole.
        if (same_style(*a, b) && b.type == PrimType::ARC && same_float(a->p[0], b.p[0]) &&
            same_float(a->p[1], b.p[1]) && same_float(a->p[2], b.p[2]) && same_float(a->p[3], b.p[3]) &&
            (dashed(b) || (a->p[5] - a->p[4] < 360.0f && b.p[5] - b.p[4] < 360.0f))) {
            // An arc end moved: the span it travelled, caps included.
            if (same_float(a->p[4], b.p[4])) {
                add_arc_span(sink, *a, b, true);
                continue;
            }
            if (same_float(a->p[5], b.p[5])) {
                add_arc_span(sink, *a, b, false);
                continue;
            }
        }
        if (same_style(*a, b) && b.type == PrimType::LINE && same_float(a->p[4], b.p[4])) {
            // A bar end moved: the stretch between the old and the new end.
            const bool start_same = same_float(a->p[0], b.p[0]) && same_float(a->p[1], b.p[1]);
            const bool end_same = same_float(a->p[2], b.p[2]) && same_float(a->p[3], b.p[3]);
            if (start_same || end_same) {
                const int k = start_same ? 2 : 0;
                Box box;
                box.add(a->p[k], a->p[k + 1], b.p[4] / 2.0f);
                box.add(b.p[k], b.p[k + 1], b.p[4] / 2.0f);
                sink.add(box.area());
                continue;
            }
        }
        if (same_style(*a, b) && b.type == PrimType::RECT && same_float(a->p[0], b.p[0]) &&
            same_float(a->p[2], b.p[2])) {
            // A strip's bar grew or shrank from its base: the stretch between the old and the new
            // far edge. One that crossed the base keeps neither edge, and is repainted whole.
            const bool top_same = same_float(a->p[1], b.p[1]);
            const bool bottom_same = same_float(a->p[1] + a->p[3], b.p[1] + b.p[3]);
            if (top_same || bottom_same) {
                const float ya = top_same ? a->p[1] + a->p[3] : a->p[1];
                const float yb = top_same ? b.p[1] + b.p[3] : b.p[1];
                Box box;
                box.add(b.p[0], ya);
                box.add(b.p[0] + b.p[2], yb);
                sink.add(box.area());
                continue;
            }
        }
        if (same_style(*a, b) && b.type == PrimType::TEXT && same_float(a->p[0], b.p[0]) &&
            same_float(a->p[1], b.p[1])) {
            // A value's digits: only the glyph cells that changed (88.8 to 88.9 is one cell).
            add_changed_glyphs(sink, *a, b);
            continue;
        }
        if (same_style(*a, b) && (b.type == PrimType::POLYLINE || b.type == PrimType::POLYFILL) &&
            a->point_count == b.point_count && same_float(a->p[0], b.p[0])) {
            add_changed_segments(sink, before, *a, after, b);
            continue;
        }
        if (same_style(*a, b) && b.type == PrimType::POLYGON) {
            // A needle that turned: slices across where it was and where it is, together.
            const PointF* polys[2] = {before.points() + a->first_point, after.points() + b.first_point};
            const uint16_t counts[2] = {a->point_count, b.point_count};
            add_polygons(sink, polys, counts, 2);
            continue;
        }
        sink.add_all(before, *a);
        sink.add_all(after, b);
    }
    for (std::size_t o = 0; o < before.count(); o++) {
        if (!matched[o]) {
            sink.add_all(before, before.at(o));
        }
    }
    return sink.count();
}

}  // namespace gauge_render
}  // namespace obduck
