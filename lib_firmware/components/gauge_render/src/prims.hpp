#pragma once

// What a widget draws, as a list of primitives: arcs, lines, triangles, discs, rectangles, text
// and polylines, in panel pixels and in draw order.
//
// The painter (painter.hpp) turns a widget's scene into this list; the LVGL canvas (canvas.hpp)
// draws it; and diff() compares the list a widget drew last with the one it draws now, so the
// renderer invalidates only what moved: the span an arc end or a bar end travelled, the old and the
// new glyphs of a text (only the cells that changed, when it stays where it was), the polyline
// segments that changed (docs/18-gauge-styles.md "Repaints on a value change"). A state change changes many primitives and so repaints most of the widget, which the
// spec allows.
//
// Everything here is fixed-size. A list lives in storage the renderer reserves once (D-092).
//
// Segments (led_segments) and a tick fan (tick_scale) are one dashed arc or line each, not one
// primitive a segment or a tick. A full-face tick_scale dial has 97 ticks on its track and up to
// as many on its indicator, past what a list holds; and a dashed arc whose end moved diffs as any arc does, so
// a value step repaints the span between its old and new end, which is the segments that changed.
// The canvas draws each dash in the area being refreshed as its own LVGL line and skips the rest,
// so drawing a few segments costs a few calls, not the whole fan's.

#include "gauge_styles_generated.hpp"

#include "lvgl.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_render {

using gauge_styles::Part;

constexpr std::size_t MAX_PRIMS = 112;
constexpr std::size_t MAX_POINTS = 288;
constexpr std::size_t MAX_PRIM_TEXT = 24;
// What one more invalidated area costs, in the pixels the panel link could have sent instead: LVGL
// renders each area as its own pass over the tree, and the flush sends each to its own panel
// window. An area is split, or two are joined, by this. A first estimate, to be measured on the
// Gauge (about 150 us an area, at 2.5 px/us).
constexpr int32_t AREA_COST_PX = 384;

struct PointF {
    float x = 0.0f;
    float y = 0.0f;
};

enum class PrimType : uint8_t {
    // A stroked arc of centre radius r and width w from a0 to a1 degrees (0 = 3 o'clock,
    // clockwise); a1 - a0 >= 360 is a full ring.
    ARC = 0,
    LINE = 1,
    TRIANGLE = 2,
    DISC = 3,
    RECT = 4,
    // A rectangle's outline: x, y, w, h, corner radius, stroke width.
    RECT_BORDER = 5,
    // Text with its baseline at y, anchored at x.
    TEXT = 6,
    // A stroked polyline through `points`; a NaN point breaks it.
    POLYLINE = 7,
    // The area between a polyline and the horizontal line y = p[0], filled; a NaN point breaks it.
    POLYFILL = 8,
    // A filled convex polygon through `points`, three or four of them: a needle.
    POLYGON = 9
};

enum class Anchor : uint8_t {
    MIDDLE = 0,
    START = 1,
    END = 2
};

struct Prim {
    PrimType type = PrimType::LINE;
    Part part = Part::TRACK;
    // Which instance of a numbered part: a column, a ring, a trail segment.
    uint8_t instance = 0;
    bool round = false;
    Anchor anchor = Anchor::MIDDLE;
    bool closed = false;
    uint32_t color = 0;
    // A dash pattern when both lengths are above 0: dashes dash_on pixels long and dash_off apart
    // (an arc's measured at its radius r), and where one begins. ARC: dash_phase is the angle in
    // degrees at which a dash begins, and every period from it. LINE: the distance along the
    // line's direction (the dot product of a point with its unit vector) at which one begins.
    // Either way the pattern is fixed on the panel, so it stays put while an end moves: a value
    // step lights or darkens whole segments and repaints only those. POLYLINE: unused; the pattern
    // starts at its first point and runs on across its vertices.
    float dash_on = 0.0f;
    float dash_off = 0.0f;
    float dash_phase = 0.0f;
    // ARC: cx, cy, r, w, a0, a1. LINE: x0, y0, x1, y1, w. TRIANGLE: x0, y0, x1, y1, x2, y2.
    // DISC: cx, cy, r. RECT: x, y, w, h. RECT_BORDER: x, y, w, h, radius, width.
    // TEXT: x, baseline. POLYLINE: width. POLYFILL: base y.
    float p[6] = {};
    const lv_font_t* font = nullptr;
    char text[MAX_PRIM_TEXT] = {};
    // POLYLINE, POLYFILL and POLYGON: points[first_point] up to first_point + point_count.
    uint16_t first_point = 0;
    uint16_t point_count = 0;
    // What the primitive covers, in panel pixels, inclusive.
    lv_area_t bbox = {};
};

class PrimList {
public:
    void clear();

    std::size_t count() const {
        return count_;
    }
    const Prim& at(std::size_t index) const {
        return prims_[index];
    }
    // For the painter's sort into draw order only.
    Prim* mutable_prims() {
        return prims_;
    }
    const PointF* points() const {
        return points_;
    }
    // True when a primitive or a point was dropped because the list was full. The renderer
    // counts it; it is a bug in the painter's bounds, never a reason to allocate.
    bool overflowed() const {
        return overflowed_;
    }

    void arc(Part part, uint8_t instance, float cx, float cy, float r, float w, float a0, float a1,
             uint32_t color, bool round);
    // A butt-ended arc in dashes `on` pixels long and `off` apart at radius r, one beginning at
    // `phase_deg` and every period from it.
    void dashed_arc(Part part, uint8_t instance, float cx, float cy, float r, float w, float a0, float a1,
                    uint32_t color, float on, float off, float phase_deg);
    // A dashed line's pattern starts at its first point.
    void line(Part part, uint8_t instance, float x0, float y0, float x1, float y1, uint32_t color,
              float w, bool round, float dash_on = 0.0f, float dash_off = 0.0f);
    // A butt-ended line in dashes `on` pixels long and `off` apart, one beginning at (ox, oy) on
    // its line and every period from it: a bar's blocks, counted from the track's start.
    void dashed_line(Part part, uint8_t instance, float x0, float y0, float x1, float y1, uint32_t color,
                     float w, float on, float off, float ox, float oy);
    void triangle(Part part, uint8_t instance, float x0, float y0, float x1, float y1, float x2,
                  float y2, uint32_t color);
    void disc(Part part, uint8_t instance, float cx, float cy, float r, uint32_t color);
    void rect(Part part, uint8_t instance, float x, float y, float w, float h, uint32_t color);
    void rect_border(Part part, uint8_t instance, float x, float y, float w, float h, float radius,
                     float width, uint32_t color);
    void text(Part part, uint8_t instance, float x, float baseline, Anchor anchor,
              const lv_font_t* font, uint32_t color, const char* text);
    // Starts a run of points for polyline() or polyfill(); returns false when there is no room.
    bool begin_points();
    void add_point(float x, float y);
    void polyline(Part part, uint8_t instance, uint32_t color, float width, bool round,
                  float dash_on = 0.0f, float dash_off = 0.0f, bool closed = false);
    void polyfill(Part part, uint8_t instance, float base_y, uint32_t color);
    // The points since begin_points(), three or four, in order around a convex shape.
    void polygon(Part part, uint8_t instance, uint32_t color);

private:
    Prim* push(PrimType type, Part part, uint8_t instance, uint32_t color);
    Prim* push_arc(Part part, uint8_t instance, float cx, float cy, float r, float w, float a0, float a1,
                   uint32_t color, bool round);
    Prim* push_line(Part part, uint8_t instance, float x0, float y0, float x1, float y1, uint32_t color,
                    float w, bool round, float dash_on, float dash_off);

    Prim prims_[MAX_PRIMS];
    PointF points_[MAX_POINTS];
    std::size_t count_ = 0;
    uint16_t point_count_ = 0;
    uint16_t run_start_ = 0;
    bool overflowed_ = false;
};

// The rectangles to repaint when a widget that drew `before` now draws `after`, anti-aliasing
// included. Returns how many were written; when there are more than `capacity`, the ones that
// cost the fewest extra pixels to join are joined.
std::size_t diff(const PrimList& before, const PrimList& after, lv_area_t* areas,
                 std::size_t capacity);

// Every area a primitive covers: an arc as thin slices of itself, a long diagonal line or needle in
// pieces, a rounded outline as four strips, so a full ring is repainted as the ring and not the
// square around it.
std::size_t prim_areas(const PrimList& list, const Prim& prim, lv_area_t* areas,
                       std::size_t capacity);

// The ring LVGL draws for an arc of centre radius r and width w: its outer radius and width in
// whole pixels, the width no more than the radius. canvas.cpp draws an arc's middle, its end pieces
// and its caps on this ring, about the arc's centre rounded to a whole pixel.
struct ArcRing {
    int32_t outer = 0;
    int32_t width = 0;
};
ArcRing arc_ring(float r, float w);

// How canvas.cpp draws a solid arc from a0 to a1 degrees that is not a full ring. LVGL's arc takes
// its angles in whole degrees, and the ends belong at their exact angle: so LVGL draws the middle,
// from `from_deg` to `to_deg`, and a four-sided piece is drawn at each end, from the exact end to
// ARC_PIECE_OVERLAP_PX past LVGL's own end, so that each edge between the two lies where the other
// covers every pixel. An arc too short for a middle is one piece from a0 to a1.
struct ArcPieces {
    bool middle = false;
    int32_t from_deg = 0;
    int32_t to_deg = 0;
    // The start piece runs from a0 to start_until, the end piece from end_from to a1.
    float start_until = 0.0f;
    float end_from = 0.0f;
};
constexpr float ARC_PIECE_OVERLAP_PX = 2.5f;
ArcPieces arc_pieces(float r, float w, float a0, float a1);

// The width in pixels of `text` in `font` (LVGL's own measure, kerning included).
int32_t text_width(const lv_font_t* font, const char* text);

// Where a TEXT primitive's label is drawn, in panel pixels: the left edge of its first glyph's pen
// position, and the rows its glyphs' ink can reach, `top` to `bottom`, from the baseline by the
// font's ink (fonts.hpp's text_ink), not by its line height. canvas.cpp draws there, and the dirty
// regions are measured from there, so the two cannot disagree.
void text_origin(const Prim& prim, int32_t& left, int32_t& top, int32_t& bottom);

}  // namespace gauge_render
}  // namespace obduck
