#include "canvas.hpp"

#include "obduck/gauge_render/fonts.hpp"

#include <cmath>

namespace obduck {
namespace gauge_render {
namespace {

int32_t ri(float v) {
    return static_cast<int32_t>(std::lround(v));
}

int32_t width_px(float w) {
    const int32_t px = ri(w);
    return px < 1 ? 1 : px;
}

bool visible(const lv_layer_t* layer, const lv_area_t& area) {
    const lv_area_t& clip = layer->_clip_area;
    return area.x1 <= clip.x2 && area.x2 >= clip.x1 && area.y1 <= clip.y2 && area.y2 >= clip.y1;
}

bool segment_visible(const lv_layer_t* layer, float x0, float y0, float x1, float y1, float pad) {
    lv_area_t a;
    a.x1 = static_cast<int32_t>(std::floor((x0 < x1 ? x0 : x1) - pad)) - 2;
    a.x2 = static_cast<int32_t>(std::ceil((x0 > x1 ? x0 : x1) + pad)) + 2;
    a.y1 = static_cast<int32_t>(std::floor((y0 < y1 ? y0 : y1) - pad)) - 2;
    a.y2 = static_cast<int32_t>(std::ceil((y0 > y1 ? y0 : y1) + pad)) + 2;
    return visible(layer, a);
}

void segment(lv_layer_t* layer, float x0, float y0, float x1, float y1, uint32_t color, float w,
             bool round) {
    if (!segment_visible(layer, x0, y0, x1, y1, w)) {
        return;
    }
    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.color = lv_color_hex(color);
    dsc.width = width_px(w);
    dsc.opa = LV_OPA_COVER;
    dsc.p1.x = x0;
    dsc.p1.y = y0;
    dsc.p2.x = x1;
    dsc.p2.y = y1;
    dsc.round_start = round ? 1 : 0;
    dsc.round_end = round ? 1 : 0;
    lv_draw_line(layer, &dsc);
}

void fill_rect(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color,
               int32_t radius);

// Draws a path's dashes as SVG does: the pattern runs on across its vertices, `into` pixels into
// a period at the path's start. LVGL dashes only horizontal and vertical lines, from the screen's
// own origin.
class Dasher {
public:
    Dasher(lv_layer_t* layer, uint32_t color, float width, float on, float off, float into = 0.0f)
        : layer_(layer), color_(color), width_(width), on_(on), off_(off) {
        const float period = on + off;
        if (period > 0.0f) {
            float at = std::fmod(into, period);
            at = at < 0.0f ? at + period : at;
            drawing_ = at < on;
            into_ = drawing_ ? at : at - on;
        }
    }

    void run(float x0, float y0, float x1, float y1) {
        float length = std::hypot(x1 - x0, y1 - y0);
        if (length <= 0.0f) {
            return;
        }
        const float ux = (x1 - x0) / length;
        const float uy = (y1 - y0) / length;
        float at = 0.0f;
        while (at < length) {
            const float left = (drawing_ ? on_ : off_) - into_;
            const float step = left < length - at ? left : length - at;
            if (drawing_) {
                piece(x0 + ux * at, y0 + uy * at, x0 + ux * (at + step), y0 + uy * (at + step));
            }
            at += step;
            into_ += step;
            if (into_ >= (drawing_ ? on_ : off_) - 1e-4f) {
                into_ = 0.0f;
                drawing_ = !drawing_;
            }
        }
    }

private:
    // A dash along an axis is a rectangle with its edges rounded to the nearest pixel, as gen.py's
    // anti-aliased one mostly is; LVGL's line takes its ends down to whole pixels, and a block
    // that ends 0.7 px short of the track's would leave a pixel of the track beside it. A piece
    // under a pixel long, where a pattern's period is cut at the path's end, is no pixel of it.
    void piece(float xa, float ya, float xb, float yb) {
        const float half = width_ / 2.0f;
        if ((ya == yb || xa == xb) && std::fabs(xb - xa) + std::fabs(yb - ya) < 1.0f) {
            return;
        }
        if (ya == yb) {
            fill_rect(layer_, ri(xa < xb ? xa : xb), ri(ya - half), ri(xa < xb ? xb : xa) - 1, ri(ya + half) - 1, color_, 0);
        } else if (xa == xb) {
            fill_rect(layer_, ri(xa - half), ri(ya < yb ? ya : yb), ri(xa + half) - 1, ri(ya < yb ? yb : ya) - 1, color_, 0);
        } else {
            segment(layer_, xa, ya, xb, yb, color_, width_, false);
        }
    }

    lv_layer_t* layer_;
    uint32_t color_;
    float width_;
    float on_;
    float off_;
    bool drawing_ = true;
    float into_ = 0.0f;
};

// A dash shorter than this is rounding at a snapped end, not a segment or a tick.
constexpr float MIN_DASH_PX = 0.25f;
constexpr float PI_F = 3.14159265358979f;

// A dashed arc: each dash a radial line as long as the band is wide and as wide as the dash is
// long, centred on the dash's middle angle. LVGL's own arc takes whole degrees, and a tick is 0.9
// of one at the Gauge's radius; at that radius a straight dash strays from the curved one by a
// tenth of a pixel for a tick and under a pixel for a segment. LVGL takes a line's ends down to
// whole pixels, so they are given half a pixel more: rounded, as the track's and the
// indicator's dashes are to agree where they overlap.
void draw_dashed_arc(const Prim& p, lv_layer_t* layer) {
    const float cx = p.p[0], cy = p.p[1], r = p.p[2], w = p.p[3], a0 = p.p[4], a1 = p.p[5];
    if (r <= 0.0f || a1 <= a0) {
        return;
    }
    const float px_deg = PI_F * r / 180.0f;
    const float period = (p.dash_on + p.dash_off) / px_deg;
    const float on = p.dash_on / px_deg;
    for (float start = p.dash_phase + std::floor((a0 - p.dash_phase) / period) * period; start < a1;
         start += period) {
        const float s = start > a0 ? start : a0;
        const float e = start + on < a1 ? start + on : a1;
        if ((e - s) * px_deg < MIN_DASH_PX) {
            continue;
        }
        const float t = (s + e) / 2.0f * PI_F / 180.0f;
        const float c = std::cos(t);
        const float n = std::sin(t);
        const float ri0 = r - w / 2.0f;
        const float ro0 = r + w / 2.0f;
        segment(layer, cx + ri0 * c + 0.5f, cy + ri0 * n + 0.5f, cx + ro0 * c + 0.5f, cy + ro0 * n + 0.5f, p.color,
                (e - s) * px_deg, false);
    }
}

void draw_arc(const Prim& p, lv_layer_t* layer) {
    const float span = p.p[5] - p.p[4];
    if (span <= 0.0f) {
        return;
    }
    if (p.dash_on > 0.0f && p.dash_off > 0.0f) {
        draw_dashed_arc(p, layer);
        return;
    }
    lv_draw_arc_dsc_t dsc;
    lv_draw_arc_dsc_init(&dsc);
    dsc.color = lv_color_hex(p.color);
    dsc.width = width_px(p.p[3]);
    dsc.radius = static_cast<uint16_t>(ri(p.p[2] + p.p[3] / 2.0f));
    dsc.center.x = ri(p.p[0]);
    dsc.center.y = ri(p.p[1]);
    dsc.opa = LV_OPA_COVER;
    dsc.rounded = p.round ? 1 : 0;
    if (span >= 360.0f) {
        dsc.start_angle = 0.0f;
        dsc.end_angle = 360.0f;
    } else {
        float a0 = std::fmod(p.p[4], 360.0f);
        if (a0 < 0.0f) {
            a0 += 360.0f;
        }
        float a1 = a0 + span;
        if (a1 > 360.0f) {
            a1 -= 360.0f;
        }
        dsc.start_angle = a0;
        dsc.end_angle = a1;
    }
    lv_draw_arc(layer, &dsc);
}

void draw_line(const Prim& p, lv_layer_t* layer) {
    if (p.dash_on > 0.0f && p.dash_off > 0.0f) {
        // How far into its pattern the line starts: its start's distance along it from where a
        // dash begins (prims.hpp).
        const float length = std::hypot(p.p[2] - p.p[0], p.p[3] - p.p[1]);
        if (length <= 0.0f) {
            return;
        }
        const float along = (p.p[0] * (p.p[2] - p.p[0]) + p.p[1] * (p.p[3] - p.p[1])) / length;
        Dasher dasher(layer, p.color, p.p[4], p.dash_on, p.dash_off, along - p.dash_phase);
        dasher.run(p.p[0], p.p[1], p.p[2], p.p[3]);
        return;
    }
    segment(layer, p.p[0], p.p[1], p.p[2], p.p[3], p.color, p.p[4], p.round);
}

void draw_triangle(const Prim& p, lv_layer_t* layer) {
    lv_draw_triangle_dsc_t dsc;
    lv_draw_triangle_dsc_init(&dsc);
    dsc.color = lv_color_hex(p.color);
    dsc.opa = LV_OPA_COVER;
    for (int i = 0; i < 3; i++) {
        dsc.p[i].x = p.p[2 * i];
        dsc.p[i].y = p.p[2 * i + 1];
    }
    lv_draw_triangle(layer, &dsc);
}

void triangle(lv_layer_t* layer, const PointF& a, const PointF& b, const PointF& c, uint32_t color) {
    lv_draw_triangle_dsc_t dsc;
    lv_draw_triangle_dsc_init(&dsc);
    dsc.color = lv_color_hex(color);
    dsc.opa = LV_OPA_COVER;
    dsc.p[0].x = a.x;
    dsc.p[0].y = a.y;
    dsc.p[1].x = b.x;
    dsc.p[1].y = b.y;
    dsc.p[2].x = c.x;
    dsc.p[2].y = c.y;
    lv_draw_triangle(layer, &dsc);
}

// A convex polygon of three or four points, ABCD in order around it. Two triangles meeting along
// a diagonal would leave a faint seam on it: each covers the pixels there only in part, and the
// background shows through both. So a quad is three triangles that overlap - ABC and ABD, which
// share ABX where the diagonals cross at X, and CD with a point inside ABX - and every edge
// between two of them lies inside a third, but at the quad's own corners.
void draw_polygon(const PrimList& list, const Prim& p, lv_layer_t* layer) {
    const PointF* q = list.points() + p.first_point;
    if (p.point_count == 3) {
        triangle(layer, q[0], q[1], q[2], p.color);
        return;
    }
    if (p.point_count != 4) {
        return;
    }
    // X: where AC meets BD.
    const float ex = q[2].x - q[0].x, ey = q[2].y - q[0].y;
    const float fx = q[3].x - q[1].x, fy = q[3].y - q[1].y;
    const float d = ex * fy - ey * fx;
    if (std::fabs(d) < 1e-6f) {
        return;
    }
    const float t = ((q[1].x - q[0].x) * fy - (q[1].y - q[0].y) * fx) / d;
    const PointF x = {q[0].x + ex * t, q[0].y + ey * t};
    // Halfway from X to the middle of AB: inside ABX, and so inside both ABC and ABD.
    const PointF inner = {(x.x + (q[0].x + q[1].x) / 2.0f) / 2.0f, (x.y + (q[0].y + q[1].y) / 2.0f) / 2.0f};
    triangle(layer, q[0], q[1], q[2], p.color);
    triangle(layer, q[0], q[1], q[3], p.color);
    triangle(layer, q[2], q[3], inner, p.color);
}

void fill_rect(lv_layer_t* layer, int32_t x1, int32_t y1, int32_t x2, int32_t y2, uint32_t color,
               int32_t radius) {
    if (x2 < x1 || y2 < y1) {
        return;
    }
    lv_area_t area = {x1, y1, x2, y2};
    if (!visible(layer, area)) {
        return;
    }
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_color = lv_color_hex(color);
    dsc.bg_opa = LV_OPA_COVER;
    dsc.radius = radius;
    dsc.border_width = 0;
    dsc.outline_width = 0;
    dsc.shadow_width = 0;
    lv_draw_rect(layer, &dsc, &area);
}

void draw_disc(const Prim& p, lv_layer_t* layer) {
    const float cx = p.p[0], cy = p.p[1], r = p.p[2];
    fill_rect(layer, ri(cx - r), ri(cy - r), ri(cx + r) - 1, ri(cy + r) - 1, p.color, LV_RADIUS_CIRCLE);
}

void draw_rect(const Prim& p, lv_layer_t* layer) {
    fill_rect(layer, ri(p.p[0]), ri(p.p[1]), ri(p.p[0] + p.p[2]) - 1, ri(p.p[1] + p.p[3]) - 1, p.color, 0);
}

void draw_rect_border(const Prim& p, lv_layer_t* layer) {
    const float half = p.p[5] / 2.0f;
    lv_area_t area = {ri(p.p[0] - half), ri(p.p[1] - half), ri(p.p[0] + p.p[2] + half) - 1,
                      ri(p.p[1] + p.p[3] + half) - 1};
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_opa = LV_OPA_TRANSP;
    dsc.border_color = lv_color_hex(p.color);
    dsc.border_opa = LV_OPA_COVER;
    dsc.border_width = width_px(p.p[5]);
    dsc.radius = ri(p.p[4] + half);
    dsc.outline_width = 0;
    dsc.shadow_width = 0;
    lv_draw_rect(layer, &dsc, &area);
}

void draw_text(const Prim& p, lv_layer_t* layer) {
    if (p.font == nullptr) {
        return;
    }
    const int32_t width = text_width(p.font, p.text);
    int32_t left = 0;
    int32_t top = 0;
    int32_t bottom = 0;
    text_origin(p, left, top, bottom);
    lv_area_t area;
    area.x1 = left;
    area.y1 = top;
    area.x2 = area.x1 + width + 4;
    area.y2 = bottom;
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.font = p.font;
    // LVGL puts a line's baseline line_height - base_line below the line's top, which is the area's
    // top moved by ofs_y. The area starts at the ink's top row, so the line's top is moved up by the
    // difference, which puts the baseline where text_origin() has it, and then down by the font's
    // drop (fonts.hpp).
    const TextInk ink = text_ink(p.font);
    dsc.ofs_y = ink.above - (p.font->line_height - p.font->base_line) + ink.drop;
    dsc.color = lv_color_hex(p.color);
    dsc.opa = LV_OPA_COVER;
    dsc.align = LV_TEXT_ALIGN_LEFT;
    dsc.text = p.text;
    // LVGL renders the text after this event returns, and the list is reused before then.
    dsc.text_local = 1;
    lv_draw_label(layer, &dsc, &area);
}

void draw_polyline(const PrimList& list, const Prim& p, lv_layer_t* layer) {
    const PointF* pts = list.points() + p.first_point;
    const uint16_t n = p.point_count;
    const uint16_t segments = (p.closed && n > 2) ? n : static_cast<uint16_t>(n - 1);
    const bool dashed = p.dash_on > 0 && p.dash_off > 0;
    Dasher dasher(layer, p.color, p.p[0], p.dash_on, p.dash_off);
    for (uint16_t s = 0; s < segments; s++) {
        const PointF& a = pts[s];
        const PointF& b = pts[(s + 1) % n];
        if (!std::isfinite(a.x) || !std::isfinite(a.y) || !std::isfinite(b.x) || !std::isfinite(b.y)) {
            continue;
        }
        if (dashed) {
            dasher.run(a.x, a.y, b.x, b.y);
        } else {
            segment(layer, a.x, a.y, b.x, b.y, p.color, p.p[0], p.round);
        }
    }
}

// The area between the polyline and y = base, as one-pixel columns merged where their top is the
// same. Its top edge is not anti-aliased: the plot line is drawn over it.
void draw_polyfill(const PrimList& list, const Prim& p, lv_layer_t* layer) {
    const PointF* pts = list.points() + p.first_point;
    const float base = p.p[0];
    const int32_t base_i = ri(base);
    int32_t run_x = 0;
    int32_t run_top = 0;
    int32_t run_bottom = -1;
    bool in_run = false;
    const auto flush = [&](int32_t x_end) {
        if (in_run) {
            fill_rect(layer, run_x, run_top, x_end, run_bottom, p.color, 0);
        }
        in_run = false;
    };
    for (uint16_t s = 0; s + 1 < p.point_count; s++) {
        const PointF& a = pts[s];
        const PointF& b = pts[s + 1];
        if (!std::isfinite(a.y) || !std::isfinite(b.y) || b.x <= a.x) {
            continue;
        }
        if (!segment_visible(layer, a.x, a.y < base ? a.y : base, b.x, b.y > base ? b.y : base, 0.0f) &&
            !segment_visible(layer, a.x, base, b.x, base, 0.0f)) {
            flush(ri(a.x) - 1);
            continue;
        }
        const int32_t x_start = ri(a.x);
        const int32_t x_stop = ri(b.x);
        for (int32_t x = x_start; x < x_stop; x++) {
            const float t = (static_cast<float>(x) + 0.5f - a.x) / (b.x - a.x);
            const float yl = a.y + (b.y - a.y) * (t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t));
            const int32_t yl_i = ri(yl);
            const int32_t top = yl_i < base_i ? yl_i : base_i;
            const int32_t bottom = (yl_i < base_i ? base_i : yl_i) - 1;
            if (in_run && top == run_top && bottom == run_bottom) {
                continue;
            }
            flush(x - 1);
            if (bottom >= top) {
                in_run = true;
                run_x = x;
                run_top = top;
                run_bottom = bottom;
            }
        }
        if (s + 2 >= p.point_count || !std::isfinite(pts[s + 2].y)) {
            flush(x_stop - 1);
        }
    }
    flush(run_x);
}

}  // namespace

void draw_prims(const PrimList& list, lv_layer_t* layer) {
    for (std::size_t i = 0; i < list.count(); i++) {
        const Prim& p = list.at(i);
        if (!visible(layer, p.bbox)) {
            continue;
        }
        switch (p.type) {
            case PrimType::ARC: draw_arc(p, layer); break;
            case PrimType::LINE: draw_line(p, layer); break;
            case PrimType::TRIANGLE: draw_triangle(p, layer); break;
            case PrimType::DISC: draw_disc(p, layer); break;
            case PrimType::RECT: draw_rect(p, layer); break;
            case PrimType::RECT_BORDER: draw_rect_border(p, layer); break;
            case PrimType::TEXT: draw_text(p, layer); break;
            case PrimType::POLYLINE: draw_polyline(list, p, layer); break;
            case PrimType::POLYFILL: draw_polyfill(list, p, layer); break;
            case PrimType::POLYGON: draw_polygon(list, p, layer); break;
        }
    }
}

}  // namespace gauge_render
}  // namespace obduck
