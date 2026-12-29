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
// REFRESH CAP. Plans come with every 20 ms tick, but a frame is the panel link's time, so the
// renderer invalidates at most DEFAULT_REFRESH_HZ times a second, by the plans' own clock. An apply
// that comes sooner draws nothing and keeps which widgets changed; the next one that may draw
// draws the newest plan, everything that changed since included, as one frame. Nor does an apply
// invalidate while LVGL has not yet refreshed what the last one did, so two applies' areas never
// meet in one refresh and overflow LVGL's buffer. The cap is the renderer's and not LVGL's refresh
// period, so the 20 ms tick and LVGL's timer stay as they are (fw_gauge/main/display).
//
// SETTINGS MODE (D-104). While ApplyOptions::settings names a page, the system screens' object
// draws that page over the whole panel (settings.hpp) and nothing else is drawn. Entering and
// leaving repaint the whole panel; a page change or "Peaks reset" is a diff of the two pages' lists.
// Plans keep coming underneath, so leaving draws the view as the newest plan has it.
//
// EASING.An arc end or a bar end moves to a new value over the style's indicator_easing_ms
// (120 ms in rounded_ring), by the plans' clock; the text, colours, warnings and states change at
// once. A widget still easing is drawn again by the next apply that may draw, dirty or not, so a
// value that stops changing still arrives. A channel that was not showing a value snaps, as does
// everything on the first apply after a build, so the golden images are drawn eased to rest.
//
// MEMORY. Everything the renderer keeps is inside this object, reserved when it is constructed:
// one scene per widget, one more to build the next, two primitive lists and the areas of one apply
// (D-092). It allocates nothing after that. LVGL's own allocations, its objects at a view build and
// its draw tasks on every refresh, are from LVGL's pool. The object is about 74 KB, so the Gauge
// places it in PSRAM; nothing in it is touched by the panel's DMA.

#include "obduck/gauge_render/settings.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"

#include "lvgl.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_render {

class PrimList;

// The brightness a light-face palette is capped at, in percent of the Gauge's brightness level,
// not of the panel's maximum, so a light face stays dimmer than a dark one at every level
// (docs/18 "Panel rules"). The share is the firmware's choice, to be judged on the board.
constexpr uint8_t LIGHT_FACE_BRIGHTNESS_CAP_PERCENT = 60;

// The level to send the panel (DCS 0x51, 0 to 255) for the Gauge's brightness `level` under a
// view's `cap_percent` (GaugeRenderer::brightness_cap_percent()), rounded to nearest.
constexpr uint8_t capped_panel_level(uint8_t level, uint8_t cap_percent) {
    return static_cast<uint8_t>((static_cast<uint32_t>(level) * (cap_percent > 100u ? 100u : cap_percent) + 50u) / 100u);
}

// LVGL keeps 32 invalidated areas a refresh (LV_INV_BUF_SIZE) and refreshes the whole screen past
// that; one apply hands it at most this many. A ring in slices would take about 40 at
// AREA_COST_PX; at this cap the edge band is joined into 24 (43.8k px, against 35.5k px at 56).
// Raising LVGL's buffer is worth it only if the Gauge measures an area as cheap as AREA_COST_PX.
constexpr std::size_t MAX_AREAS_PER_APPLY = 24;

// The display refresh's cap, in frames a second; set_refresh_cap_hz() changes it.
constexpr uint8_t DEFAULT_REFRESH_HZ = 30;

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
    // Settings mode's page (D-104), when not null: drawn over the whole panel, above a system
    // screen and the widgets, in the layout's palette. The plan is still applied underneath, so
    // the first apply without it repaints the whole view as the plan has it by then.
    const SettingsScreen* settings = nullptr;
};

struct RenderStats {
    // Over the renderer's life.
    uint32_t applies = 0;
    uint32_t widgets_repainted = 0;
    uint32_t areas_invalidated = 0;
    uint64_t pixels_invalidated = 0;
    // Times a primitive list was full. Each is a painter bug, never an allocation.
    uint32_t list_overflows = 0;
    // Applies that drew nothing yet, for the refresh cap or because LVGL had not refreshed the
    // last one's areas; what they carried is drawn by the next apply that may draw.
    uint32_t deferred = 0;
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

    // Applies a plan. The first apply after a build repaints everything, at once. After that, an
    // apply that comes sooner than the refresh cap allows, by plan.now_ms, or before LVGL has
    // refreshed the last apply's areas, draws nothing and returns false; the next apply that may
    // draw draws its own plan and every widget that changed in between. So the caller keeps
    // applying a plan every tick, as fw_gauge does, changed or not.
    bool apply(const gauge_ui::RenderPlan& plan, const ApplyOptions& options = ApplyOptions());

    // At most `hz` frames a second; 0 draws every apply. DEFAULT_REFRESH_HZ until changed.
    void set_refresh_cap_hz(uint8_t hz) {
        refresh_hz_ = hz;
    }
    uint8_t refresh_cap_hz() const {
        return refresh_hz_;
    }

    // The indicator easing, on until changed. Off, every indicator snaps to its value, as a test
    // of one step's pixels wants.
    void set_indicator_easing(bool on) {
        easing_ = on;
    }
    bool indicator_easing() const {
        return easing_;
    }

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

    bool draw(const gauge_ui::RenderPlan& plan, const ApplyOptions& options);
    void count_whole_screen();
    void queue_diff(const PrimList& before, const PrimList& after);
    void join_queued();
    bool flush_areas();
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
    // The refresh cap: how much of a frame period has passed, by the plans' clock, since the
    // last frame, at most two periods, so a 20 ms tick still averages the cap.
    uint8_t refresh_hz_ = DEFAULT_REFRESH_HZ;
    bool clock_started_ = false;
    uint32_t last_apply_ms_ = 0;
    uint32_t credit_us_ = 0;
    // Areas invalidated and not yet refreshed: cleared when LVGL draws the overlay, which covers
    // the panel and so is drawn in every refresh.
    bool outstanding_ = false;
    uint32_t outstanding_since_ms_ = 0;
    // Widgets whose changes a deferred apply kept.
    bool pending_[gauge_ui::MAX_WIDGETS_PER_VIEW] = {};
    // The indicator easing, and the widgets whose indicator is still on its way.
    bool easing_ = true;
    bool moving_[gauge_ui::MAX_WIDGETS_PER_VIEW] = {};
    RenderStats stats_;
};

}  // namespace gauge_render
}  // namespace obduck
