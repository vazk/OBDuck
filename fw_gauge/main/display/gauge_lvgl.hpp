#pragma once

// LVGL 9 rendering of a RenderPlan.
//
// DEVICE ONLY, NOT COMPILED BY DEFAULT, UNVERIFIED - see panel_sh8601.hpp.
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

namespace obduck_gauge {
namespace display {

enum class DisplayAction : uint8_t {
    NONE = 0,
    NEXT_VIEW,
    PREVIOUS_VIEW,
    OPEN_MENU
};

// Brings up LVGL, the SH8601 panel and the FT3168 touch, in the one order that works. See
// the comment in lvgl_init() for why the ordering is not the caller's business.
esp_err_t lvgl_init();

// Builds the LVGL object tree for one view. Called again when a new display bundle
// activates; the previous tree is deleted whole, never patched.
esp_err_t lvgl_build_view(const obduck::gauge_ui::View& view);

// Applies a plan. Only widgets whose `dirty` flag is set are touched.
void lvgl_apply(const obduck::gauge_ui::RenderPlan& plan);

// Touch callbacks only queue an action. The application consumes it after lv_timer_handler()
// returns, so rebuilding a view can never delete the object currently dispatching its event.
bool lvgl_take_action(DisplayAction& action_out);

// Runs LVGL's timer handler. Returns the milliseconds until it next wants to be called.
uint32_t lvgl_tick();

}  // namespace display
}  // namespace obduck_gauge
