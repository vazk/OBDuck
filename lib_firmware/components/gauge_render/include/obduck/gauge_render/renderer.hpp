#pragma once

// The Gauge's renderer: a RenderPlan, drawn with LVGL 9 in the compiled styles (D-100, GV7).
//
// It makes no decisions about the data. The interpreter (gauge_ui) has already resolved every
// channel, judged its freshness, warning and scale end, and blanked what invariants 1 and 2 say
// must be blank; the renderer draws exactly that, by the generated style tables
// (schema/generated/gauge_styles_generated.hpp). It builds on the host against LVGL 9.6.0 and runs
// in the host render harness, which compares it with the golden images.
//
// THE OBJECT TREE is built once per view, as before: a root the size of the panel, one object per
// widget, one for the system screens and one for the overlays. Each object draws its own
// primitive list in LV_EVENT_DRAW_MAIN.
//
// DIRTY REGIONS. The panel link, about 5 MB/s, is the frame's budget, so what an apply invalidates
// is kept to what changed. Applying a plan paints each changed widget's previous and next scenes
// into two primitive lists and invalidates only their difference: the arc span an indicator end
// travelled, the bar stretch, the glyph cells of a value that changed, the trace segments that
// moved and, under a strip's fill, the band between the old and the new curve. What is repainted
// whole is cut to its shape: an arc or a ring into thin row and column slices of itself, a long
// slanted line into slices across it, an outline into four strips. A value change is a few small
// rectangles; a state change is most of the widget, which docs/18 allows. The areas of one apply
// are rounded to the panel's even boundaries and joined, cheapest first, while a join costs fewer
// pixels than an area does (AREA_COST_PX) or there are more than LVGL's invalidation buffer holds,
// so they never overflow into a whole-screen refresh.
//
// MEMORY. Everything the renderer keeps is inside this object, reserved when it is constructed:
// one scene per widget, one more to build the next, two primitive lists and the areas of one apply
// (D-092). It allocates nothing after that. LVGL's own allocations, its objects at a view build and
// its draw tasks on every refresh, are from LVGL's pool. The object is about 74 KB, so the Gauge
// places it in PSRAM; nothing in it is touched by the panel's DMA.

#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"

#include "lvgl.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_render {

class PrimList;

// The brightness a light-face palette is capped at, in percent of the panel's maximum (docs/18
// "Panel rules": "The firmware caps brightness on light palettes at a compiled level"; the level
// is not given, so this is the firmware's choice, to be judged on the board).
constexpr uint8_t LIGHT_FACE_BRIGHTNESS_CAP_PERCENT = 60;

// LVGL keeps 32 invalidated areas a refresh (LV_INV_BUF_SIZE) and refreshes the whole screen past
// that; one apply hands it at most this many. A ring in slices would take about 40 at
// AREA_COST_PX; at this cap the edge band is joined into 24 (43.8k px, against 35.5k px at 56).
// Raising LVGL's buffer is worth it only if the Gauge measures an area as cheap as AREA_COST_PX.
constexpr std::size_t MAX_AREAS_PER_APPLY = 24;

struct ApplyOptions {
    // DICTIONARY_UPDATING's reason, when not null: why nothing is renderable.
    const char* reason = nullptr;
    // The built-in layout's notice (D-094 Q8).
    bool built_in_notice = false;
    // A bring-up line shown under a system screen's text. Not drawn on a layout.
    const char* notice = nullptr;
    // INCOMPATIBLE's device lines and action; null keeps the screen's sample text.
    const char* device_1 = nullptr;
    const char* device_2 = nullptr;
    const char* action = nullptr;
};

struct RenderStats {
    // Over the renderer's life.
    uint32_t applies = 0;
    uint32_t widgets_repainted = 0;
    uint32_t areas_invalidated = 0;
    uint64_t pixels_invalidated = 0;
    // Times a primitive list was full. Each is a painter bug, never an allocation.
    uint32_t list_overflows = 0;
    // The last apply alone.
    uint32_t last_areas = 0;
    uint32_t last_pixels = 0;
};

class GaugeRenderer {
public:
    GaugeRenderer();
    ~GaugeRenderer();
    GaugeRenderer(const GaugeRenderer&) = delete;
    GaugeRenderer& operator=(const GaugeRenderer&) = delete;

    // Builds the object tree for `view` under `parent`, deleting the previous one whole. `styles`
    // are the layout's style records; a widget whose style index or compiled style is missing is
    // drawn in the first compiled style. Returns false, building nothing, without a parent.
    bool build_view(lv_obj_t* parent, const gauge_ui::View& view, const gauge_ui::GaugeStyle* styles,
                    uint8_t style_count);

    // The same, with each widget's style record given directly (LayoutInterpreter's
    // style_for_widget()); a null entry is drawn in the first compiled style's default palette.
    bool build_view(lv_obj_t* parent, const gauge_ui::View& view,
                    const gauge_ui::GaugeStyle* const (&widget_styles)[gauge_ui::MAX_WIDGETS_PER_VIEW]);

    // Applies a plan. The first apply after a build repaints everything.
    void apply(const gauge_ui::RenderPlan& plan, const ApplyOptions& options = ApplyOptions());

    // The root object, for input handlers. Null before the first build.
    lv_obj_t* root() const {
        return root_;
    }

    // The brightness cap the panel applies, in percent: LIGHT_FACE_BRIGHTNESS_CAP_PERCENT while
    // the view has a light-face style, else 100. Changes only at a view build.
    uint8_t brightness_cap_percent() const {
        return brightness_cap_;
    }

    const RenderStats& stats() const {
        return stats_;
    }

    // The scenes and primitive lists (src/renderer.cpp), held in this object so that it is one
    // block wherever it is placed; the header needs no generated table.
    struct State;
    static constexpr std::size_t STATE_BYTES = 72u * 1024u;

private:
    struct Slot {
        GaugeRenderer* owner = nullptr;
        uint8_t index = 0;
    };

    static void on_widget_draw(lv_event_t* event);
    static void on_system_draw(lv_event_t* event);
    static void on_overlay_draw(lv_event_t* event);
    static void on_ext_draw_size(lv_event_t* event);

    void queue_diff(const PrimList& before, const PrimList& after);
    void join_queued();
    void flush_areas();
    void set_shift(int8_t shift_x, int8_t shift_y);

    State& state();
    const State& state() const;

    alignas(8) unsigned char storage_[STATE_BYTES];
    lv_obj_t* root_ = nullptr;
    lv_obj_t* widgets_[gauge_ui::MAX_WIDGETS_PER_VIEW] = {};
    Slot slots_[gauge_ui::MAX_WIDGETS_PER_VIEW];
    lv_obj_t* system_ = nullptr;
    lv_obj_t* overlay_ = nullptr;
    uint8_t widget_count_ = 0;
    bool force_ = true;
    int8_t shift_x_ = 0;
    int8_t shift_y_ = 0;
    uint8_t brightness_cap_ = 100;
    RenderStats stats_;
};

}  // namespace gauge_render
}  // namespace obduck
