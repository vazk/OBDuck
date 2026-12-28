#include "prims.hpp"

#include <cmath>
#include <cstring>

namespace obduck {
namespace gauge_render {
namespace {

// Anti-aliasing reaches one pixel past a shape's edge; one more keeps rounding honest.
constexpr int32_t AA_MARGIN = 2;
// A long arc is repainted as sectors this wide, so a ring costs its own tiles and not the square
// around it.
constexpr float ARC_SECTOR_DEG = 20.0f;

constexpr float PI_F = 3.14159265358979f;

int32_t floor_i(float v) {
    return static_cast<int32_t>(std::floor(v));
}
int32_t ceil_i(float v) {
    return static_cast<int32_t>(std::ceil(v));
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
           a.anchor == b.anchor && a.dash_on == b.dash_on && a.dash_off == b.dash_off &&
           a.closed == b.closed && a.color == b.color && a.font == b.font;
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

class AreaSink {
public:
    AreaSink(lv_area_t* areas, std::size_t capacity) : areas_(areas), capacity_(capacity) {
    }

    void add(const lv_area_t& area) {
        if (area.x2 < area.x1 || area.y2 < area.y1 || capacity_ == 0) {
            return;
        }
        // Inside one already there: nothing new.
        for (std::size_t i = 0; i < count_; i++) {
            if (area.x1 >= areas_[i].x1 && area.y1 >= areas_[i].y1 && area.x2 <= areas_[i].x2 &&
                area.y2 <= areas_[i].y2) {
                return;
            }
        }
        if (count_ < capacity_) {
            areas_[count_++] = area;
            return;
        }
        lv_area_t& last = areas_[capacity_ - 1];
        last.x1 = area.x1 < last.x1 ? area.x1 : last.x1;
        last.y1 = area.y1 < last.y1 ? area.y1 : last.y1;
        last.x2 = area.x2 > last.x2 ? area.x2 : last.x2;
        last.y2 = area.y2 > last.y2 ? area.y2 : last.y2;
    }

    void add_all(const PrimList& list, const Prim& prim) {
        lv_area_t parts[24];
        const std::size_t n = prim_areas(list, prim, parts, 24);
        for (std::size_t i = 0; i < n; i++) {
            add(parts[i]);
        }
    }

    std::size_t count() const {
        return count_;
    }

private:
    lv_area_t* areas_;
    std::size_t capacity_;
    std::size_t count_ = 0;
};

void add_arc_span(AreaSink& sink, const Prim& p, float a0, float a1) {
    if (a1 < a0) {
        const float t = a0;
        a0 = a1;
        a1 = t;
    }
    for (float a = a0; a < a1; a += ARC_SECTOR_DEG) {
        const float b = a + ARC_SECTOR_DEG < a1 ? a + ARC_SECTOR_DEG : a1;
        // Caps only at the span's ends: they are where the old and the new end were.
        sink.add(arc_box(p.p[0], p.p[1], p.p[2], p.p[3], a, b, p.round && (a == a0 || b == a1)).area());
    }
    if (a1 == a0) {
        sink.add(arc_box(p.p[0], p.p[1], p.p[2], p.p[3], a0, a0, p.round).area());
    }
}

void add_segment(AreaSink& sink, const PrimList& list, const Prim& p, uint16_t i, uint16_t j) {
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
    sink.add(box.area());
}

void add_changed_segments(AreaSink& sink, const PrimList& la, const Prim& a, const PrimList& lb,
                          const Prim& b) {
    const uint16_t n = a.point_count;
    const uint16_t segments = (a.closed && n > 2) ? n : static_cast<uint16_t>(n > 0 ? n - 1 : 0);
    for (uint16_t s = 0; s < segments; s++) {
        const uint16_t i = s;
        const uint16_t j = static_cast<uint16_t>((s + 1) % n);
        if (same_point(la.points()[a.first_point + i], lb.points()[b.first_point + i]) &&
            same_point(la.points()[a.first_point + j], lb.points()[b.first_point + j])) {
            continue;
        }
        add_segment(sink, la, a, i, j);
        add_segment(sink, lb, b, i, j);
    }
}

}  // namespace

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
    Prim* p = push(PrimType::ARC, part, instance, color);
    if (p == nullptr) {
        return;
    }
    p->p[0] = cx;
    p->p[1] = cy;
    p->p[2] = r;
    p->p[3] = w;
    p->p[4] = a0;
    p->p[5] = a1;
    p->round = round;
    p->bbox = arc_box(cx, cy, r, w, a0, a1, round).area();
}

void PrimList::line(Part part, uint8_t instance, float x0, float y0, float x1, float y1,
                    uint32_t color, float w, bool round, uint8_t dash_on, uint8_t dash_off) {
    Prim* p = push(PrimType::LINE, part, instance, color);
    if (p == nullptr) {
        return;
    }
    p->p[0] = x0;
    p->p[1] = y0;
    p->p[2] = x1;
    p->p[3] = y1;
    p->p[4] = w;
    p->round = round;
    p->dash_on = dash_on;
    p->dash_off = dash_off;
    Box box;
    box.add(x0, y0, w / 2.0f);
    box.add(x1, y1, w / 2.0f);
    p->bbox = box.area();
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
    const float width = static_cast<float>(text_width(font, p->text));
    const float left = anchor == Anchor::MIDDLE ? x - width / 2.0f : (anchor == Anchor::END ? x - width : x);
    const float top = baseline - static_cast<float>(font->line_height - font->base_line);
    p->bbox = area_of(left, top, left + width, top + static_cast<float>(font->line_height));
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
                        uint8_t dash_on, uint8_t dash_off, bool closed) {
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

std::size_t prim_areas(const PrimList& list, const Prim& prim, lv_area_t* areas,
                       std::size_t capacity) {
    AreaSink sink(areas, capacity);
    if (prim.type == PrimType::ARC && prim.p[5] - prim.p[4] > ARC_SECTOR_DEG) {
        const float a0 = prim.p[4];
        const float a1 = prim.p[5] - prim.p[4] >= 360.0f ? prim.p[4] + 360.0f : prim.p[5];
        add_arc_span(sink, prim, a0, a1);
    } else if ((prim.type == PrimType::POLYLINE || prim.type == PrimType::POLYFILL) &&
               prim.point_count > 2) {
        const uint16_t n = prim.point_count;
        const uint16_t segments = (prim.closed && n > 2) ? n : static_cast<uint16_t>(n - 1);
        for (uint16_t s = 0; s < segments; s++) {
            add_segment(sink, list, prim, s, static_cast<uint16_t>((s + 1) % n));
        }
    } else {
        sink.add(prim.bbox);
    }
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
        if (same_style(*a, b) && b.type == PrimType::ARC && same_float(a->p[0], b.p[0]) &&
            same_float(a->p[1], b.p[1]) && same_float(a->p[2], b.p[2]) && same_float(a->p[3], b.p[3])) {
            // An arc end moved: the span it travelled, caps included.
            if (same_float(a->p[4], b.p[4])) {
                add_arc_span(sink, b, a->p[5], b.p[5]);
                continue;
            }
            if (same_float(a->p[5], b.p[5])) {
                add_arc_span(sink, b, a->p[4], b.p[4]);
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
        if (same_style(*a, b) && (b.type == PrimType::POLYLINE || b.type == PrimType::POLYFILL) &&
            a->point_count == b.point_count && same_float(a->p[0], b.p[0])) {
            add_changed_segments(sink, before, *a, after, b);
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
