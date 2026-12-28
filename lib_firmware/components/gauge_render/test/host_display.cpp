#include "host_display.hpp"

#include <cstring>

namespace obduck {
namespace gauge_render {
namespace host {
namespace {

constexpr std::size_t PARTIAL_BYTES = static_cast<std::size_t>(PANEL_PX) * PARTIAL_LINES * 2u;

uint32_t g_now_ms = 0;
lv_display_t* g_display = nullptr;
alignas(8) uint8_t g_buffer_a[PARTIAL_BYTES];
alignas(8) uint8_t g_buffer_b[PARTIAL_BYTES];
uint16_t g_framebuffer[PANEL_PX * PANEL_PX];
FlushStats g_stats;

uint32_t tick() {
    return g_now_ms;
}

void flush(lv_display_t* display, const lv_area_t* area, uint8_t* pixels) {
    const int32_t width = area->x2 - area->x1 + 1;
    const uint16_t* source = reinterpret_cast<const uint16_t*>(pixels);
    for (int32_t y = area->y1; y <= area->y2; y++) {
        if (y < 0 || y >= PANEL_PX) {
            continue;
        }
        for (int32_t x = area->x1; x <= area->x2; x++) {
            if (x >= 0 && x < PANEL_PX) {
                g_framebuffer[y * PANEL_PX + x] = source[(y - area->y1) * width + (x - area->x1)];
            }
        }
    }
    g_stats.flushes++;
    g_stats.pixels += static_cast<uint64_t>(width) * static_cast<uint64_t>(area->y2 - area->y1 + 1);
    if (g_stats.bounds.x2 < g_stats.bounds.x1) {
        g_stats.bounds = *area;
    } else {
        g_stats.bounds.x1 = area->x1 < g_stats.bounds.x1 ? area->x1 : g_stats.bounds.x1;
        g_stats.bounds.y1 = area->y1 < g_stats.bounds.y1 ? area->y1 : g_stats.bounds.y1;
        g_stats.bounds.x2 = area->x2 > g_stats.bounds.x2 ? area->x2 : g_stats.bounds.x2;
        g_stats.bounds.y2 = area->y2 > g_stats.bounds.y2 ? area->y2 : g_stats.bounds.y2;
    }
    lv_display_flush_ready(display);
}

// As fw_gauge/main/display/gauge_lvgl.cpp does: both of the Gauge's panel controllers take column
// and row addresses on even boundaries, so every invalidated area is widened to start even and end
// odd before LVGL keeps it. The pixels flushed here are then the pixels the Gauge sends.
void on_invalidate_area(lv_event_t* event) {
    lv_area_t* area = static_cast<lv_area_t*>(lv_event_get_param(event));
    area->x1 &= ~static_cast<int32_t>(1);
    area->y1 &= ~static_cast<int32_t>(1);
    area->x2 |= 1;
    area->y2 |= 1;
}

}  // namespace

lv_display_t* start() {
    if (g_display != nullptr) {
        return g_display;
    }
    lv_init();
    lv_tick_set_cb(tick);
    g_display = lv_display_create(PANEL_PX, PANEL_PX);
    lv_display_set_color_format(g_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(g_display, flush);
    lv_display_set_buffers(g_display, g_buffer_a, g_buffer_b, PARTIAL_BYTES, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_add_event_cb(g_display, on_invalidate_area, LV_EVENT_INVALIDATE_AREA, nullptr);
    lv_obj_t* screen = lv_display_get_screen_active(g_display);
    lv_obj_set_style_bg_color(screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_scrollable(screen, false);
    return g_display;
}

void set_time(uint32_t now_ms) {
    g_now_ms = now_ms;
}

void refresh() {
    lv_refr_now(g_display);
}

const uint16_t* framebuffer() {
    return g_framebuffer;
}

const FlushStats& flush_stats() {
    return g_stats;
}

void reset_flush_stats() {
    g_stats = FlushStats();
}

void clear_framebuffer(uint16_t rgb565) {
    for (std::size_t i = 0; i < sizeof(g_framebuffer) / sizeof(g_framebuffer[0]); i++) {
        g_framebuffer[i] = rgb565;
    }
}

}  // namespace host
}  // namespace gauge_render
}  // namespace obduck
