#include "canvas.hpp"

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

// Draws a path's dashes as SVG does: the pattern starts at the path's start and runs on across
// its vertices. LVGL dashes only horizontal and vertical lines, from the screen's own origin.
class Dasher {
public:
    Dasher(lv_layer_t* layer, uint32_t color, float width, float on, float off)
        : layer_(layer), color_(color), width_(width), on_(on), off_(off) {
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
                segment(layer_, x0 + ux * at, y0 + uy * at, x0 + ux * (at + step), y0 + uy * (at + step), color_,
                        width_, false);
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
    lv_layer_t* layer_;
    uint32_t color_;
    float width_;
    float on_;
    float off_;
    bool drawing_ = true;
    float into_ = 0.0f;
};

void draw_arc(const Prim& p, lv_layer_t* layer) {
    const float span = p.p[5] - p.p[4];
    if (span <= 0.0f) {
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
    if (p.dash_on > 0 && p.dash_off > 0) {
        Dasher dasher(layer, p.color, p.p[4], p.dash_on, p.dash_off);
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
    const float x = p.p[0];
    const float left = p.anchor == Anchor::MIDDLE ? x - static_cast<float>(width) / 2.0f
                                                  : (p.anchor == Anchor::END ? x - static_cast<float>(width) : x);
    const int32_t top = ri(p.p[1]) - (p.font->line_height - p.font->base_line);
    lv_area_t area;
    area.x1 = ri(left);
    area.y1 = top;
    area.x2 = area.x1 + width + 4;
    area.y2 = top + p.font->line_height - 1;
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.font = p.font;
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
        }
    }
}

}  // namespace gauge_render
}  // namespace obduck
