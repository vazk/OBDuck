#pragma once

// LVGL 9 on the Gauge's panel, and the RenderPlan drawn by gauge_render (D-100, GV7).
//
// DEVICE ONLY, UNVERIFIED ON HARDWARE. Compiled by every build, but nothing here runs until
// board_pins.hpp has been signed off (see gauge_main.cpp).
//
// This layer makes NO decisions. It receives an obduck::gauge_ui::RenderPlan - already
// resolved, already checked for freshness, already blanked where invariants 1 and 2 say it
// must be - and hands it to obduck::gauge_render::GaugeRenderer, which draws it in the compiled
// styles and is the part the host harness tests. What stays here is the board: the panel, the
// flush, touch, IdentifyGauge's pattern and the frame statistics.
//
// TWO THINGS FROM docs/03-hardware.md THAT ARE CHEAP NOW AND EXPENSIVE LATER:
//
//   Buffers. 466 x 466 x 2 B is 434 KB per full frame. This uses TWO PARTIAL BUFFERS of
//   466 x 40 px (37,280 B each, 74,560 B total) in INTERNAL SRAM with
//   LV_DISPLAY_RENDER_MODE_PARTIAL, not one full framebuffer in PSRAM - PSRAM bandwidth is
//   the constraint, not memory size.
//
//   Dirty regions. The renderer invalidates only what a plan changed: an arc's travelled span,
//   a bar's stretch, a text, a trace segment. See gauge_render/renderer.hpp.
//
// The renderer owns the root object and the burn-in shift, which moves that one root, so a shift
// costs one full repaint every few minutes and nothing in between.

#include "obduck/gauge_render/settings.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"

#include "esp_err.h"

#include <cstdint>

namespace obduck_gauge {
namespace display {

// One recognised touch, at most one a press (gauge_ui's PressInputs). A swipe is named by the way
// the finger moved. What it means is gauge_ui's SettingsMode's to say (D-104): outside settings
// mode a horizontal swipe changes views and nothing else acts.
enum class DisplayAction : uint8_t {
    NONE = 0,
    SWIPE_LEFT,
    SWIPE_RIGHT,
    SWIPE_UP,
    SWIPE_DOWN,
    LONG_PRESS,
    TAP
};

// Render timing over one reporting window. A frame is a refresh that sent pixels, measured
// from LVGL's REFR_START to REFR_READY, so it covers rendering and the DMA transfer.
struct DisplayStats {
    uint32_t frames = 0;
    uint32_t average_us = 0;
    uint32_t worst_us = 0;
    uint32_t flush_timeouts = 0;
    // Pixels sent to the panel per frame, averaged over the window. A full frame is 217,156.
    uint32_t pixels_per_frame = 0;
};

// Identifies the panel, brings it up, and brings up LVGL and touch, in the one order that
// works, then the renderer, in PSRAM. Returns an error, having sent nothing to the panel, for a
// controller it will not drive. A touch failure is logged and is not an error: a Gauge with no
// touch still shows data.
esp_err_t lvgl_init();

// Builds the object tree for one view, each widget in its style record (LayoutInterpreter's
// style_for_widget()). Called again on a swipe and when a new display bundle activates; the
// previous tree is deleted whole, never patched. Then sends the panel the brightness the view's
// cap allows, if it changed.
esp_err_t lvgl_build_view(const obduck::gauge_ui::View& view,
                          const obduck::gauge_ui::GaugeStyle* const (&widget_styles)[obduck::gauge_ui::MAX_WIDGETS_PER_VIEW]);

// The bring-up line: the provisioned dictionary's hash, or that the Gauge waits for provisioning.
// Shown under a system screen's text, never over a layout. Decides nothing.
void lvgl_set_notice(const char* text);

// The built-in layout's notice (D-094 Q8), drawn above the degraded badge.
void lvgl_set_built_in(bool built_in);

// IdentifyGauge's pattern (D-094, docs/17 § IdentifyGauge): a ring, the word IDENTIFY and
// `code` over the whole screen, opaque, so no signal value shows while it is up. It lives on
// LVGL's top layer, so a view rebuild never deletes it, and it takes no input. Decides nothing:
// when to show it is gauge_ui's IdentifyWindow, asked through product_stack.
void lvgl_show_identify(const char* code);
void lvgl_hide_identify();

// Applies a plan. `reason`, when not null, replaces the generic words of the dictionary-updating
// screen: why nothing is renderable (RADIO OFF, OUT OF SYNC). `settings`, when not null, is settings
// mode's page, drawn over everything while the plan is applied underneath (D-104).
void lvgl_apply(const obduck::gauge_ui::RenderPlan& plan, const char* reason = nullptr,
                const obduck::gauge_render::SettingsScreen* settings = nullptr);

// The view's brightness cap, in percent of the Gauge's level: below 100 while the view has a
// light-face palette (docs/18 "Panel rules"). lvgl_build_view() sends the panel the capped level.
uint8_t lvgl_brightness_cap_percent();

// The Gauge's brightness level (DCS 0x51, 0 to 255), the active layout's (D-101): gauge_ui's
// brightness_level(). Sends nothing; the next lvgl_build_view() sends it under the view's cap.
void lvgl_set_brightness_level(uint8_t level);

// Touch callbacks only queue an action. The application consumes it after lv_timer_handler()
// returns, so rebuilding a view can never delete the object currently dispatching its event.
// `x_out` and `y_out` are where the press was, in panel pixels: what a tap is judged by.
bool lvgl_take_action(DisplayAction& action_out, int32_t& x_out, int32_t& y_out);

// Runs LVGL's timer handler. Returns the milliseconds until it next wants to be called.
uint32_t lvgl_tick();

// LVGL's own memory pool (LV_MEM_SIZE), for the status line: its size, what is in use, and the
// most ever in use. False when LVGL is built without its built-in allocator. Call it from the
// task that runs LVGL.
struct PoolUsage {
    uint32_t total = 0;
    uint32_t used = 0;
    uint32_t peak = 0;
};
bool lvgl_pool_usage(PoolUsage& usage_out);

// Copies the frame statistics gathered since the last call, and starts a new window.
void lvgl_take_stats(DisplayStats& stats_out);

}  // namespace display
}  // namespace obduck_gauge
