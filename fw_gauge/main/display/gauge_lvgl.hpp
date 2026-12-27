#pragma once

// LVGL 9 rendering of a RenderPlan.
//
// DEVICE ONLY, UNVERIFIED ON HARDWARE. Compiled by every build, but nothing here runs until
// board_pins.hpp has been signed off (see gauge_main.cpp).
//
// This layer makes NO decisions. It receives an obduck::gauge_ui::RenderPlan - already
// resolved, already checked for freshness, already blanked where invariants 1 and 2 say it
// must be - and turns it into LVGL objects. If you find yourself wanting to ask "is this
// value stale?" here, the answer belongs in the interpreter, where a host test can see it.
//
// TWO THINGS FROM docs/03-hardware.md THAT ARE CHEAP NOW AND EXPENSIVE LATER:
//
//   Buffers. 466 x 466 x 2 B is 434 KB per full frame. This uses TWO PARTIAL BUFFERS of
//   466 x 40 px (37,280 B each, 74,560 B total) in INTERNAL SRAM with
//   LV_DISPLAY_RENDER_MODE_PARTIAL, not one full framebuffer in PSRAM - PSRAM bandwidth is
//   the constraint, not memory size.
//
//   Dirty regions. Every widget is its own LVGL object and only the ones the RenderPlan
//   marks dirty are touched, so a needle sweep invalidates a few thousand pixels instead of
//   217,000. This is the part docs/10-display-ui.md says is "very hard to retrofit".
//
// The burn-in shift moves ONE root container rather than every widget, which is why a shift
// costs one full repaint every few minutes and nothing in between.

#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"

#include "esp_err.h"

#include <cstdint>

namespace obduck_gauge {
namespace display {

enum class DisplayAction : uint8_t {
    NONE = 0,
    NEXT_VIEW,
    PREVIOUS_VIEW,
    OPEN_MENU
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
// works. Returns an error, having sent nothing to the panel, for a controller it will not
// drive. A touch failure is logged and is not an error: a Gauge with no touch still shows data.
esp_err_t lvgl_init();

// Builds the LVGL object tree for one view. Called again when a new display bundle
// activates; the previous tree is deleted whole, never patched.
esp_err_t lvgl_build_view(const obduck::gauge_ui::View& view);

// One line of text at the foot of the screen: the provisioned dictionary's hash, or that the
// Gauge waits for provisioning. Repainted only when the text changes. Decides nothing.
void lvgl_set_notice(const char* text);

// IdentifyGauge's pattern (D-094, docs/17 § IdentifyGauge): a ring, the word IDENTIFY and
// `code` over the whole screen, opaque, so no signal value shows while it is up. It lives on
// LVGL's top layer, so a view rebuild never deletes it, and it takes no input. Decides nothing:
// when to show it is gauge_ui's IdentifyWindow, asked through product_stack.
void lvgl_show_identify(const char* code);
void lvgl_hide_identify();

// Applies a plan. Only widgets whose `dirty` flag is set are touched. While the whole screen has
// one status (nothing renderable, waiting for the vehicle, no data), the widgets are hidden and
// that status is the one large label in the centre. `reason`, when not null, replaces the
// generic word for a screen with nothing renderable: why it is not (RADIO OFF, OUT OF SYNC).
void lvgl_apply(const obduck::gauge_ui::RenderPlan& plan, const char* reason = nullptr);

// Touch callbacks only queue an action. The application consumes it after lv_timer_handler()
// returns, so rebuilding a view can never delete the object currently dispatching its event.
bool lvgl_take_action(DisplayAction& action_out);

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
