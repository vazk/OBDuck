#pragma once

// LVGL on the host, drawing into a 466 x 466 RGB565 framebuffer through two partial buffers of
// 466 x 40 lines, the Gauge's own arrangement (fw_gauge/main/display/gauge_lvgl.hpp), so a
// refresh is split into the same bands it is on the board, and every invalidated area is rounded to
// even boundaries as the Gauge's panels need. The clock is the caller's.

#include "lvgl.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_render {
namespace host {

constexpr int32_t PANEL_PX = 466;
constexpr int32_t PARTIAL_LINES = 40;

struct FlushStats {
    // Since the last reset.
    uint32_t flushes = 0;
    uint64_t pixels = 0;
    // The union of every flushed area, or empty.
    lv_area_t bounds = {0, 0, -1, -1};
};

// lv_init() and the display. Call once per process.
lv_display_t* start();

void set_time(uint32_t now_ms);

// Renders every invalidated area now.
void refresh();

// The framebuffer, row by row, PANEL_PX x PANEL_PX native RGB565.
const uint16_t* framebuffer();

const FlushStats& flush_stats();
void reset_flush_stats();

// Fills the framebuffer with `rgb565`, so a test can see which pixels a refresh wrote.
void clear_framebuffer(uint16_t rgb565);

}  // namespace host
}  // namespace gauge_render
}  // namespace obduck
