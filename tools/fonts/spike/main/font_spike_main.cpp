// The GV6 font spike: LVGL 9's Tiny TTF against bitmap fonts, on the Gauge board.
//
// TEST EQUIPMENT, NOT A PRODUCT. It brings up the panel the way fw_gauge does (panel.cpp, two
// partial buffers in internal SRAM, the same flush path), measures, prints one block, and then
// prints the same block again every PRINT_PERIOD_MS so a late serial connection still catches
// it. tools/fonts/read_spike_log.py turns the block into tables. What each record means is in
// rollout/execution/gv6-font-spike.md.
//
// What it measures, with esp_timer:
//
//   glyph   each of the 14 value glyphs fetched through LVGL's font API: the first time (Tiny
//           TTF rasterises it into its cache) and again (from the cache). For the bitmap fonts
//           both are a decode from flash. Also the LVGL memory a Tiny TTF font and its full
//           cache take, per size.
//   render  "88.8" and "-0.45" drawn as a label, from a font with a cold cache and then cached:
//           render_* times rendering alone, with the flush discarded; frame_* is the whole
//           frame to the panel, including the last transfer.
//   full    a full-screen redraw of one 140 px value.
//   steady  300 frames of changing values from warm fonts: LVGL's allocations in that run
//           (counted by wrapping lv_malloc_core), and the change in free system heap.
//
// LVGL's built-in allocator gets a PSRAM pool beside its internal one, reserved once at boot.
// Whether the glyph cache can live there, with no system heap allocation after warm-up, is
// what `steady` answers (D-092).

#include "display/board_pins.hpp"
#include "display/panel.hpp"
#include "spike_fonts.h"

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace {

using namespace obduck_gauge;

const char* TAG = "font_spike";

constexpr uint32_t PRINT_PERIOD_MS = 10000;
constexpr uint32_t FLUSH_TIMEOUT_MS = 200;
// LVGL's second pool, in PSRAM, for the Tiny TTF caches and the glyph scratch buffers. 1 MB is
// far more than the measured need; the block reports the peak.
constexpr size_t PSRAM_POOL_BYTES = 1024 * 1024;
constexpr size_t PSRAM_POOL_CHUNK_BYTES = 64 * 1024;
constexpr uint32_t TTF_CACHE_GLYPHS = CONFIG_LV_TINY_TTF_CACHE_GLYPH_CNT;
constexpr int CACHED_RUNS = 20;
constexpr int FULL_RUNS = 10;
constexpr int STEADY_FRAMES = 300;
constexpr uint32_t BACKGROUND_RGB = 0x000000;
constexpr uint32_t TEXT_RGB = 0xFFFFFF;

const char* const VALUE_GLYPHS = "0123456789.-+:";
const char* const RENDER_TEXTS[] = {"88.8", "-0.45"};
const char* const STEADY_TEXTS[] = {"88.8", "-0.45", "12:34", "+7.06", "99.9", "0.00", "5.12", "-3.7"};
constexpr int TTF_SIZES[] = {44, 84, 140, 200};

extern "C" const uint8_t ttf_start[] asm("_binary_spike_value_face_ttf_start");
extern "C" const uint8_t ttf_end[] asm("_binary_spike_value_face_ttf_end");

// ------------------------------------------------------------------ LVGL allocation counter

volatile uint32_t g_lv_allocs = 0;
volatile uint32_t g_lv_allocs_psram = 0;
volatile uint64_t g_lv_alloc_bytes = 0;

}  // namespace

extern "C" void* __real_lv_malloc_core(size_t size);
extern "C" void* __real_lv_realloc_core(void* pointer, size_t size);

extern "C" void* __wrap_lv_malloc_core(size_t size) {
    void* pointer = __real_lv_malloc_core(size);
    g_lv_allocs = g_lv_allocs + 1;
    g_lv_alloc_bytes = g_lv_alloc_bytes + size;
    if (pointer != nullptr && esp_ptr_external_ram(pointer)) {
        g_lv_allocs_psram = g_lv_allocs_psram + 1;
    }
    return pointer;
}

extern "C" void* __wrap_lv_realloc_core(void* pointer, size_t size) {
    void* result = __real_lv_realloc_core(pointer, size);
    g_lv_allocs = g_lv_allocs + 1;
    g_lv_alloc_bytes = g_lv_alloc_bytes + size;
    if (result != nullptr && esp_ptr_external_ram(result)) {
        g_lv_allocs_psram = g_lv_allocs_psram + 1;
    }
    return result;
}

namespace {

// ------------------------------------------------------------------ display, as fw_gauge does it

lv_display_t* g_display = nullptr;
SemaphoreHandle_t g_flush_done = nullptr;
volatile uint32_t g_flush_started = 0;
volatile uint32_t g_flush_completed = 0;
// Rendering alone: the flush callback hands the buffer straight back and sends nothing.
bool g_discard_flush = false;
uint32_t g_flush_timeouts = 0;

volatile int g_isr_core = -1;

bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*, void*) {
    g_isr_core = xPortGetCoreID();
    g_flush_completed = g_flush_completed + 1;
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(g_flush_done, &woken);
    // esp_lcd's SPI IO ignores this callback's return value, so without a yield here the woken
    // task runs only at the next tick: 10 ms per transfer at 100 Hz.
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
    return woken == pdTRUE;
}

void flush_callback(lv_display_t* display, const lv_area_t* area, uint8_t* pixels) {
    if (g_discard_flush) {
        lv_display_flush_ready(display);
        return;
    }
    lv_draw_sw_rgb565_swap(pixels, lv_area_get_size(area));
    xSemaphoreTake(g_flush_done, 0);
    g_flush_started = g_flush_started + 1;
    const esp_err_t status = esp_lcd_panel_draw_bitmap(display::panel_handle(), area->x1, area->y1,
                                                       area->x2 + 1, area->y2 + 1, pixels);
    if (status != ESP_OK) {
        g_flush_completed = g_flush_completed + 1;
        lv_display_flush_ready(display);
    }
}

void flush_wait(lv_display_t*) {
    if (xSemaphoreTake(g_flush_done, pdMS_TO_TICKS(FLUSH_TIMEOUT_MS)) != pdTRUE) {
        g_flush_timeouts++;
    }
}

void on_invalidate_area(lv_event_t* event) {
    lv_area_t* area = static_cast<lv_area_t*>(lv_event_get_param(event));
    area->x1 &= ~static_cast<int32_t>(1);
    area->y1 &= ~static_cast<int32_t>(1);
    area->x2 |= 1;
    area->y2 |= 1;
}

uint32_t lvgl_millis() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

// One refresh, timed. With the flush live it waits for the last transfer as well, which
// lv_refr_now leaves in flight; LVGL's own wait then finds the completion already given.
uint32_t timed_refresh() {
    const int64_t start = esp_timer_get_time();
    lv_refr_now(g_display);
    if (!g_discard_flush) {
        const int64_t deadline = start + static_cast<int64_t>(FLUSH_TIMEOUT_MS) * 1000;
        while (g_flush_completed != g_flush_started && esp_timer_get_time() < deadline) {
        }
    }
    return static_cast<uint32_t>(esp_timer_get_time() - start);
}

// The panel link alone, without LVGL: how long one draw_bitmap of N full-width lines takes from
// the call to the transfer-done interrupt, one at a time and queued back to back, and what the
// CPU byte swap before each flush costs. Printed as LINK lines before the result block.
void measure_link() {
    uint8_t* buffer = static_cast<uint8_t*>(
        heap_caps_malloc(board::PARTIAL_BUFFER_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    if (buffer == nullptr) {
        ESP_LOGE(TAG, "LINK no buffer");
        return;
    }
    std::memset(buffer, 0, board::PARTIAL_BUFFER_BYTES);
    const int width = board::PANEL_WIDTH_PX;
    const int height = board::PANEL_HEIGHT_PX;

    const int64_t swap_start = esp_timer_get_time();
    for (int i = 0; i < 20; i = i + 1) {
        lv_draw_sw_rgb565_swap(buffer, static_cast<uint32_t>(width) * board::PARTIAL_BUFFER_LINES);
    }
    ESP_LOGI(TAG, "LINK swap lines=%d bytes=%u us=%u", board::PARTIAL_BUFFER_LINES,
             static_cast<unsigned>(board::PARTIAL_BUFFER_BYTES),
             static_cast<unsigned>((esp_timer_get_time() - swap_start) / 20));

    const int line_counts[] = {2, 10, 20, 40};
    for (const int lines : line_counts) {
        const int chunks = height / lines;
        const uint32_t bytes = static_cast<uint32_t>(width) * lines * 2u;
        // One at a time: call, then wait for the interrupt.
        int64_t start = esp_timer_get_time();
        for (int i = 0; i < chunks; i = i + 1) {
            xSemaphoreTake(g_flush_done, 0);
            esp_lcd_panel_draw_bitmap(display::panel_handle(), 0, i * lines, width, i * lines + lines, buffer);
            xSemaphoreTake(g_flush_done, pdMS_TO_TICKS(FLUSH_TIMEOUT_MS));
        }
        const int64_t serial_us = esp_timer_get_time() - start;
        // One at a time again, spinning on the completion count instead of the semaphore.
        start = esp_timer_get_time();
        for (int i = 0; i < chunks; i = i + 1) {
            const uint32_t before = g_flush_completed;
            esp_lcd_panel_draw_bitmap(display::panel_handle(), 0, i * lines, width, i * lines + lines, buffer);
            const int64_t limit = esp_timer_get_time() + 100000;
            while (g_flush_completed == before && esp_timer_get_time() < limit) {
            }
        }
        const int64_t spin_us = esp_timer_get_time() - start;
        while (xSemaphoreTake(g_flush_done, 0) == pdTRUE) {
        }
        // Back to back: queue every chunk, then count the interrupts.
        const uint32_t done_before = g_flush_completed;
        start = esp_timer_get_time();
        for (int i = 0; i < chunks; i = i + 1) {
            esp_lcd_panel_draw_bitmap(display::panel_handle(), 0, i * lines, width, i * lines + lines, buffer);
        }
        const int64_t deadline = start + 2000000;
        while (g_flush_completed - done_before < static_cast<uint32_t>(chunks) && esp_timer_get_time() < deadline) {
        }
        const int64_t queued_us = esp_timer_get_time() - start;
        while (xSemaphoreTake(g_flush_done, 0) == pdTRUE) {
        }
        const double total = static_cast<double>(bytes) * chunks;
        ESP_LOGI(TAG, "LINK lines=%d chunk_bytes=%u chunks=%d serial_us_per_chunk=%u serial_MBps=%.2f spin_us_per_chunk=%u spin_MBps=%.2f queued_us_total=%u queued_MBps=%.2f task_core=%d isr_core=%d tick_hz=%u",
                 lines, static_cast<unsigned>(bytes), chunks, static_cast<unsigned>(serial_us / chunks),
                 total / static_cast<double>(serial_us), static_cast<unsigned>(spin_us / chunks),
                 total / static_cast<double>(spin_us), static_cast<unsigned>(queued_us),
                 total / static_cast<double>(queued_us), xPortGetCoreID(), g_isr_core,
                 static_cast<unsigned>(configTICK_RATE_HZ));
    }
    heap_caps_free(buffer);
    // These transfers counted completions without starts; timed_refresh() compares the two.
    g_flush_started = g_flush_completed;
}

esp_err_t display_init(display::PanelIdentity& identity_out) {
    esp_err_t status = display::panel_identify(identity_out);
    if (status != ESP_OK) {
        return status;
    }
    g_flush_done = xSemaphoreCreateBinary();
    if (g_flush_done == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    status = display::panel_init(identity_out, on_color_trans_done, nullptr);
    if (status != ESP_OK) {
        return status;
    }
    lv_init();
    lv_tick_set_cb(lvgl_millis);
    uint8_t* buffer_a = static_cast<uint8_t*>(
        heap_caps_malloc(board::PARTIAL_BUFFER_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    uint8_t* buffer_b = static_cast<uint8_t*>(
        heap_caps_malloc(board::PARTIAL_BUFFER_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    if (buffer_a == nullptr || buffer_b == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    g_display = lv_display_create(board::PANEL_WIDTH_PX, board::PANEL_HEIGHT_PX);
    if (g_display == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_color_format(g_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(g_display, flush_callback);
    lv_display_set_flush_wait_cb(g_display, flush_wait);
    lv_display_set_buffers(g_display, buffer_a, buffer_b, board::PARTIAL_BUFFER_BYTES,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_add_event_cb(g_display, on_invalidate_area, LV_EVENT_INVALIDATE_AREA, nullptr);
    return ESP_OK;
}

// ------------------------------------------------------------------ results

struct HeapSnapshot {
    uint32_t internal_free = 0;
    uint32_t internal_largest = 0;
    uint32_t internal_min = 0;
    uint32_t psram_free = 0;
    uint32_t psram_min = 0;
};

HeapSnapshot heap_now() {
    HeapSnapshot snapshot;
    snapshot.internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    snapshot.internal_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    snapshot.internal_min = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    snapshot.psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    snapshot.psram_min = heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM);
    return snapshot;
}

struct LvMem {
    uint32_t total = 0;
    uint32_t used = 0;
    uint32_t used_cnt = 0;
    uint32_t peak = 0;
};

LvMem lv_mem_now() {
    lv_mem_monitor_t monitor;
    lv_mem_monitor(&monitor);
    LvMem mem;
    mem.total = static_cast<uint32_t>(monitor.total_size);
    mem.used = static_cast<uint32_t>(monitor.total_size - monitor.free_size);
    mem.used_cnt = static_cast<uint32_t>(monitor.used_cnt);
    mem.peak = static_cast<uint32_t>(monitor.max_used);
    return mem;
}

struct GlyphResult {
    char font[24] = {};
    int size = 0;
    uint32_t first_total_us = 0;
    uint32_t first_max_us = 0;
    uint32_t cached_total_us = 0;
    uint32_t cached_max_us = 0;
    uint32_t font_bytes = 0;
    uint32_t cache_bytes = 0;
    uint32_t largest_box = 0;
};

struct RenderResult {
    char font[24] = {};
    int size = 0;
    const char* text = "";
    uint32_t first_us = 0;
    uint32_t render_avg_us = 0;
    uint32_t render_max_us = 0;
    uint32_t frame_avg_us = 0;
    uint32_t frame_max_us = 0;
    int32_t width = 0;
    int32_t height = 0;
};

struct FullResult {
    char font[24] = {};
    int size = 0;
    uint32_t render_avg_us = 0;
    uint32_t frame_avg_us = 0;
    uint32_t frame_max_us = 0;
};

struct SteadyResult {
    char font[24] = {};
    int size = 0;
    uint32_t frames = 0;
    uint32_t lv_allocs = 0;
    uint32_t lv_allocs_psram = 0;
    uint32_t lv_alloc_bytes = 0;
    int32_t lv_used_delta = 0;
    int32_t lv_blocks_delta = 0;
    int32_t lv_peak_delta = 0;
    int32_t internal_free_delta = 0;
    int32_t psram_free_delta = 0;
    int32_t internal_min_delta = 0;
    uint32_t frame_avg_us = 0;
};

constexpr int MAX_GLYPH_RESULTS = 12;
constexpr int MAX_RENDER_RESULTS = 16;
constexpr int MAX_FULL_RESULTS = 4;
constexpr int MAX_STEADY_RESULTS = 4;

struct Results {
    bool done = false;
    const char* controller = "unknown";
    uint32_t ttf_bytes = 0;
    HeapSnapshot heap_boot;
    HeapSnapshot heap_display;
    HeapSnapshot heap_pool;
    HeapSnapshot heap_end;
    LvMem lv_end;
    uint32_t ttf_cache_bytes_3 = 0;
    GlyphResult glyphs[MAX_GLYPH_RESULTS];
    int glyph_count = 0;
    RenderResult renders[MAX_RENDER_RESULTS];
    int render_count = 0;
    FullResult fulls[MAX_FULL_RESULTS];
    int full_count = 0;
    SteadyResult steadies[MAX_STEADY_RESULTS];
    int steady_count = 0;
    uint32_t stack_free = 0;
    uint32_t flush_timeouts = 0;
};

Results g_results;

// ------------------------------------------------------------------ measurements

lv_draw_buf_t* g_glyph_buf = nullptr;

// Fetches one glyph through LVGL's font API, as a label draw does: descriptor, then the
// bitmap into a scratch buffer, then release. Returns the microseconds it took.
uint32_t fetch_glyph(const lv_font_t* font, uint32_t letter, uint32_t& box_out) {
    const int64_t start = esp_timer_get_time();
    lv_font_glyph_dsc_t glyph;
    std::memset(&glyph, 0, sizeof(glyph));
    if (g_glyph_buf != nullptr && lv_font_get_glyph_dsc(font, &glyph, letter, 0)) {
        lv_draw_buf_reshape(g_glyph_buf, LV_COLOR_FORMAT_A8, glyph.box_w, glyph.box_h, LV_STRIDE_AUTO);
        lv_font_get_glyph_bitmap(&glyph, g_glyph_buf);
        lv_font_glyph_release_draw_data(&glyph);
        box_out = static_cast<uint32_t>(glyph.box_w) * glyph.box_h;
    }
    return static_cast<uint32_t>(esp_timer_get_time() - start);
}

void measure_glyphs(const char* name, const lv_font_t* font, int size, uint32_t font_bytes, uint32_t mem_before) {
    if (g_results.glyph_count >= MAX_GLYPH_RESULTS || font == nullptr) {
        return;
    }
    GlyphResult& result = g_results.glyphs[g_results.glyph_count++];
    std::snprintf(result.font, sizeof(result.font), "%s", name);
    result.size = size;
    result.font_bytes = font_bytes;
    for (const char* letter = VALUE_GLYPHS; *letter != '\0'; letter++) {
        uint32_t box = 0;
        const uint32_t elapsed = fetch_glyph(font, static_cast<uint8_t>(*letter), box);
        result.first_total_us += elapsed;
        if (elapsed > result.first_max_us) {
            result.first_max_us = elapsed;
        }
        if (box > result.largest_box) {
            result.largest_box = box;
        }
    }
    const uint32_t used = lv_mem_now().used;
    result.cache_bytes = used > mem_before + font_bytes ? used - mem_before - font_bytes : 0;
    for (const char* letter = VALUE_GLYPHS; *letter != '\0'; letter++) {
        uint32_t box = 0;
        const uint32_t elapsed = fetch_glyph(font, static_cast<uint8_t>(*letter), box);
        result.cached_total_us += elapsed;
        if (elapsed > result.cached_max_us) {
            result.cached_max_us = elapsed;
        }
    }
}

lv_font_t* create_ttf(int size) {
    return lv_tiny_ttf_create_data_ex(ttf_start, static_cast<size_t>(ttf_end - ttf_start), size,
                                      LV_FONT_KERNING_NORMAL, TTF_CACHE_GLYPHS);
}

lv_obj_t* make_label(const lv_font_t* font, const char* text) {
    lv_obj_t* label = lv_label_create(lv_screen_active());
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(TEXT_RGB), 0);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    return label;
}

void measure_render(const char* name, const lv_font_t* font, int size, const char* text) {
    if (g_results.render_count >= MAX_RENDER_RESULTS || font == nullptr) {
        return;
    }
    RenderResult& result = g_results.renders[g_results.render_count++];
    std::snprintf(result.font, sizeof(result.font), "%s", name);
    result.size = size;
    result.text = text;
    lv_obj_t* label = make_label(font, text);
    lv_obj_update_layout(label);
    result.width = lv_obj_get_width(label);
    result.height = lv_obj_get_height(label);

    g_discard_flush = true;
    result.first_us = timed_refresh();
    uint64_t total = 0;
    for (int run = 0; run < CACHED_RUNS; run++) {
        lv_obj_invalidate(label);
        const uint32_t elapsed = timed_refresh();
        total += elapsed;
        if (elapsed > result.render_max_us) {
            result.render_max_us = elapsed;
        }
    }
    result.render_avg_us = static_cast<uint32_t>(total / CACHED_RUNS);

    g_discard_flush = false;
    total = 0;
    for (int run = 0; run < CACHED_RUNS; run++) {
        lv_obj_invalidate(label);
        const uint32_t elapsed = timed_refresh();
        total += elapsed;
        if (elapsed > result.frame_max_us) {
            result.frame_max_us = elapsed;
        }
    }
    result.frame_avg_us = static_cast<uint32_t>(total / CACHED_RUNS);
    lv_obj_delete(label);
    timed_refresh();
}

void measure_full(const char* name, const lv_font_t* font, int size) {
    if (g_results.full_count >= MAX_FULL_RESULTS || font == nullptr) {
        return;
    }
    FullResult& result = g_results.fulls[g_results.full_count++];
    std::snprintf(result.font, sizeof(result.font), "%s", name);
    result.size = size;
    lv_obj_t* label = make_label(font, "88.8");
    g_discard_flush = false;
    timed_refresh();

    g_discard_flush = true;
    uint64_t total = 0;
    for (int run = 0; run < FULL_RUNS; run++) {
        lv_obj_invalidate(lv_screen_active());
        total += timed_refresh();
    }
    result.render_avg_us = static_cast<uint32_t>(total / FULL_RUNS);

    g_discard_flush = false;
    total = 0;
    for (int run = 0; run < FULL_RUNS; run++) {
        lv_obj_invalidate(lv_screen_active());
        const uint32_t elapsed = timed_refresh();
        total += elapsed;
        if (elapsed > result.frame_max_us) {
            result.frame_max_us = elapsed;
        }
    }
    result.frame_avg_us = static_cast<uint32_t>(total / FULL_RUNS);
    lv_obj_delete(label);
    timed_refresh();
}

void measure_steady(const char* name, const lv_font_t* font, int size) {
    if (g_results.steady_count >= MAX_STEADY_RESULTS || font == nullptr) {
        return;
    }
    SteadyResult& result = g_results.steadies[g_results.steady_count++];
    std::snprintf(result.font, sizeof(result.font), "%s", name);
    result.size = size;
    constexpr int text_count = sizeof(STEADY_TEXTS) / sizeof(STEADY_TEXTS[0]);
    lv_obj_t* label = make_label(font, STEADY_TEXTS[0]);
    g_discard_flush = false;
    // Warm-up: every text once, so every glyph it uses is in the cache.
    for (int index = 0; index < text_count; index++) {
        lv_label_set_text(label, STEADY_TEXTS[index]);
        timed_refresh();
    }
    const HeapSnapshot heap_before = heap_now();
    const LvMem mem_before = lv_mem_now();
    const uint32_t allocs_before = g_lv_allocs;
    const uint32_t psram_before = g_lv_allocs_psram;
    const uint64_t bytes_before = g_lv_alloc_bytes;
    uint64_t total = 0;
    for (int frame = 0; frame < STEADY_FRAMES; frame++) {
        lv_label_set_text(label, STEADY_TEXTS[frame % text_count]);
        total += timed_refresh();
    }
    const HeapSnapshot heap_after = heap_now();
    const LvMem mem_after = lv_mem_now();
    result.frames = STEADY_FRAMES;
    result.lv_allocs = g_lv_allocs - allocs_before;
    result.lv_allocs_psram = g_lv_allocs_psram - psram_before;
    result.lv_alloc_bytes = static_cast<uint32_t>(g_lv_alloc_bytes - bytes_before);
    result.lv_used_delta = static_cast<int32_t>(mem_after.used) - static_cast<int32_t>(mem_before.used);
    result.lv_blocks_delta = static_cast<int32_t>(mem_after.used_cnt) - static_cast<int32_t>(mem_before.used_cnt);
    result.lv_peak_delta = static_cast<int32_t>(mem_after.peak) - static_cast<int32_t>(mem_before.peak);
    result.internal_free_delta =
        static_cast<int32_t>(heap_after.internal_free) - static_cast<int32_t>(heap_before.internal_free);
    result.psram_free_delta = static_cast<int32_t>(heap_after.psram_free) - static_cast<int32_t>(heap_before.psram_free);
    result.internal_min_delta =
        static_cast<int32_t>(heap_after.internal_min) - static_cast<int32_t>(heap_before.internal_min);
    result.frame_avg_us = static_cast<uint32_t>(total / STEADY_FRAMES);
    lv_obj_delete(label);
    timed_refresh();
}

const lv_font_t* bitmap_font(const char* name) {
    for (size_t index = 0; index < SPIKE_FONT_COUNT; index++) {
        if (std::strcmp(SPIKE_FONT_TABLE[index].name, name) == 0) {
            return SPIKE_FONT_TABLE[index].font;
        }
    }
    ESP_LOGE(TAG, "no bitmap font %s in this build", name);
    return nullptr;
}

void run_measurements() {
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(BACKGROUND_RGB), 0);
    lv_obj_set_style_bg_opa(lv_screen_active(), LV_OPA_COVER, 0);
    g_discard_flush = false;
    timed_refresh();
    // A 200 px digit's box fits 200 x 220 A8, 44 KB, under the TLSF's largest block.
    g_glyph_buf = lv_draw_buf_create(200, 220, LV_COLOR_FORMAT_A8, LV_STRIDE_AUTO);
    if (g_glyph_buf == nullptr) {
        ESP_LOGE(TAG, "no glyph buffer: the glyph measurements are skipped");
    }

    // Tiny TTF: one font per size, kept for the steady-state run. Each font's bytes are what
    // creating it took; its cache's are what fetching all 14 glyphs added.
    lv_font_t* ttf_fonts[sizeof(TTF_SIZES) / sizeof(TTF_SIZES[0])] = {};
    for (size_t index = 0; index < sizeof(TTF_SIZES) / sizeof(TTF_SIZES[0]); index++) {
        const uint32_t before = lv_mem_now().used;
        ttf_fonts[index] = create_ttf(TTF_SIZES[index]);
        const uint32_t font_bytes = lv_mem_now().used - before;
        measure_glyphs("ttf", ttf_fonts[index], TTF_SIZES[index], font_bytes, before);
    }
    for (int index = 0; index < g_results.glyph_count; index++) {
        const GlyphResult& glyph = g_results.glyphs[index];
        if (glyph.size == 44 || glyph.size == 84 || glyph.size == 140) {
            g_results.ttf_cache_bytes_3 += glyph.font_bytes + glyph.cache_bytes;
        }
    }

    struct BitmapCase {
        const char* label;
        const char* name;
        int size;
    };
    const BitmapCase bitmaps[] = {
        {"bmp_4bpp_rle", "value_nunito_800_44", 44},
        {"bmp_4bpp_rle", "value_nunito_800_84", 84},
        {"bmp_4bpp_rle", "value_nunito_800_140", 140},
        {"bmp_4bpp_raw", "spike_nunito_800_140_4bpp_raw", 140},
        {"bmp_2bpp_rle", "spike_nunito_800_140_2bpp_rle", 140},
        {"bmp_4bpp_rle", "spike_nunito_800_200_4bpp_rle", 200},
    };
    for (const BitmapCase& bitmap : bitmaps) {
        measure_glyphs(bitmap.label, bitmap_font(bitmap.name), bitmap.size, 0, lv_mem_now().used);
    }

    // Labels. Each Tiny TTF case gets a new font, so its first frame starts from a cold cache.
    for (const int size : {140, 200}) {
        for (const char* text : RENDER_TEXTS) {
            lv_font_t* cold = create_ttf(size);
            measure_render("ttf", cold, size, text);
            lv_tiny_ttf_destroy(cold);
        }
    }
    for (const BitmapCase& bitmap : bitmaps) {
        if (bitmap.size < 140) {
            continue;
        }
        for (const char* text : RENDER_TEXTS) {
            measure_render(bitmap.label, bitmap_font(bitmap.name), bitmap.size, text);
        }
    }

    lv_font_t* ttf_140 = ttf_fonts[2];
    measure_full("ttf", ttf_140, 140);
    measure_full("bmp_4bpp_rle", bitmap_font("value_nunito_800_140"), 140);

    measure_steady("ttf", ttf_140, 140);
    measure_steady("ttf", ttf_fonts[3], 200);
    measure_steady("bmp_4bpp_rle", bitmap_font("value_nunito_800_140"), 140);

    g_results.heap_end = heap_now();
    g_results.lv_end = lv_mem_now();
    g_results.stack_free = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr));
    g_results.flush_timeouts = g_flush_timeouts;
    g_results.done = true;
}

// ------------------------------------------------------------------ output

void print_heap(const char* when, const HeapSnapshot& heap) {
    std::printf("heap when=%s internal_free=%u internal_largest=%u internal_min=%u psram_free=%u psram_min=%u\n",
                when, static_cast<unsigned>(heap.internal_free), static_cast<unsigned>(heap.internal_largest),
                static_cast<unsigned>(heap.internal_min), static_cast<unsigned>(heap.psram_free),
                static_cast<unsigned>(heap.psram_min));
}

// One block, the same every time. Each line is a record name and key=value pairs, no spaces in
// a value. read_spike_log.py reads the last complete block in a log.
void print_results() {
    const Results& r = g_results;
    std::printf("\n=== FONT_SPIKE BEGIN 1 ===\n");
    std::printf("meta lvgl=%d.%d.%d face=%s ttf_bytes=%u cpu_mhz=%d lv_pool_bytes=%d psram_pool_bytes=%u "
                "ttf_cache_glyphs=%u bitmap_fonts=%u value_faces=%d panel=%s done=%d\n",
                LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH, SPIKE_VALUE_FACE_NAME,
                static_cast<unsigned>(r.ttf_bytes), CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, CONFIG_LV_MEM_SIZE,
                static_cast<unsigned>(PSRAM_POOL_BYTES), static_cast<unsigned>(TTF_CACHE_GLYPHS),
                static_cast<unsigned>(SPIKE_FONT_COUNT), SPIKE_VALUE_FACE_COUNT, r.controller, r.done ? 1 : 0);
    print_heap("boot", r.heap_boot);
    print_heap("display", r.heap_display);
    print_heap("pool", r.heap_pool);
    print_heap("end", r.heap_end);
    for (int index = 0; index < r.glyph_count; index++) {
        const GlyphResult& g = r.glyphs[index];
        std::printf("glyph font=%s size=%d glyphs=14 first_total_us=%u first_max_us=%u cached_total_us=%u "
                    "cached_max_us=%u font_bytes=%u cache_bytes=%u largest_box_px=%u\n",
                    g.font, g.size, static_cast<unsigned>(g.first_total_us), static_cast<unsigned>(g.first_max_us),
                    static_cast<unsigned>(g.cached_total_us), static_cast<unsigned>(g.cached_max_us),
                    static_cast<unsigned>(g.font_bytes), static_cast<unsigned>(g.cache_bytes),
                    static_cast<unsigned>(g.largest_box));
    }
    for (int index = 0; index < r.render_count; index++) {
        const RenderResult& x = r.renders[index];
        std::printf("render font=%s size=%d text=%s first_us=%u render_avg_us=%u render_max_us=%u frame_avg_us=%u "
                    "frame_max_us=%u w=%d h=%d\n",
                    x.font, x.size, x.text, static_cast<unsigned>(x.first_us), static_cast<unsigned>(x.render_avg_us),
                    static_cast<unsigned>(x.render_max_us), static_cast<unsigned>(x.frame_avg_us),
                    static_cast<unsigned>(x.frame_max_us), static_cast<int>(x.width), static_cast<int>(x.height));
    }
    for (int index = 0; index < r.full_count; index++) {
        const FullResult& f = r.fulls[index];
        std::printf("full font=%s size=%d text=88.8 render_avg_us=%u frame_avg_us=%u frame_max_us=%u\n", f.font, f.size,
                    static_cast<unsigned>(f.render_avg_us), static_cast<unsigned>(f.frame_avg_us),
                    static_cast<unsigned>(f.frame_max_us));
    }
    for (int index = 0; index < r.steady_count; index++) {
        const SteadyResult& s = r.steadies[index];
        std::printf("steady font=%s size=%d frames=%u frame_avg_us=%u lv_allocs=%u lv_allocs_psram=%u lv_alloc_bytes=%u "
                    "lv_used_delta=%d lv_blocks_delta=%d lv_peak_delta=%d internal_free_delta=%d psram_free_delta=%d "
                    "internal_min_delta=%d\n",
                    s.font, s.size, static_cast<unsigned>(s.frames), static_cast<unsigned>(s.frame_avg_us),
                    static_cast<unsigned>(s.lv_allocs), static_cast<unsigned>(s.lv_allocs_psram),
                    static_cast<unsigned>(s.lv_alloc_bytes), static_cast<int>(s.lv_used_delta),
                    static_cast<int>(s.lv_blocks_delta), static_cast<int>(s.lv_peak_delta),
                    static_cast<int>(s.internal_free_delta), static_cast<int>(s.psram_free_delta),
                    static_cast<int>(s.internal_min_delta));
    }
    std::printf("pool lv_total=%u lv_used=%u lv_peak=%u lv_blocks=%u ttf_cache_bytes_44_84_140=%u\n",
                static_cast<unsigned>(r.lv_end.total), static_cast<unsigned>(r.lv_end.used),
                static_cast<unsigned>(r.lv_end.peak), static_cast<unsigned>(r.lv_end.used_cnt),
                static_cast<unsigned>(r.ttf_cache_bytes_3));
    std::printf("stack main_free_bytes=%u flush_timeouts=%u\n", static_cast<unsigned>(r.stack_free),
                static_cast<unsigned>(r.flush_timeouts));
    std::printf("=== FONT_SPIKE END ===\n");
    std::fflush(stdout);
}

}  // namespace

extern "C" void app_main() {
    g_results.heap_boot = heap_now();
    g_results.ttf_bytes = static_cast<uint32_t>(ttf_end - ttf_start);
    // The owner's sign-off of the pin map, as fw_gauge reads it (display/board_pins.hpp).
    const volatile bool signed_off = board::PINS_VERIFIED;
    if (!signed_off) {
        ESP_LOGE(TAG, "fw_gauge/main/display/board_pins.hpp is not signed off: the spike drives no pin");
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(PRINT_PERIOD_MS));
        }
    }
    display::PanelIdentity identity;
    const esp_err_t status = display_init(identity);
    if (status != ESP_OK) {
        ESP_LOGE(TAG, "display bring-up failed: %s", esp_err_to_name(status));
        while (true) {
            vTaskDelay(pdMS_TO_TICKS(PRINT_PERIOD_MS));
        }
    }
    g_results.controller = display::panel_controller_name(identity.controller);
    g_results.heap_display = heap_now();

    // LVGL's TLSF refuses a pool larger than its largest block, 1 << ceil(log2(LV_MEM_SIZE)):
    // 64 KB with the product's 40 KB pool. A single 1 MB pool was refused, and the first glyph
    // then crashed on a null buffer. So the PSRAM goes in as 64 KB pools, and no single
    // allocation may exceed about 64 KB. LVGL 9.6's LV_MEM_POOL_EXPAND_SIZE_KILOBYTES would
    // raise the limit, but nothing maps it to the TLSF any more.
    size_t pooled = 0;
    while (pooled < PSRAM_POOL_BYTES) {
        void* pool = heap_caps_malloc(PSRAM_POOL_CHUNK_BYTES, MALLOC_CAP_SPIRAM);
        if (pool == nullptr || lv_mem_add_pool(pool, PSRAM_POOL_CHUNK_BYTES) == nullptr) {
            break;
        }
        pooled += PSRAM_POOL_CHUNK_BYTES;
    }
    if (pooled < PSRAM_POOL_BYTES) {
        ESP_LOGE(TAG, "only %u of %u B of PSRAM pools for LVGL", static_cast<unsigned>(pooled),
                 static_cast<unsigned>(PSRAM_POOL_BYTES));
    }
    g_results.heap_pool = heap_now();

    measure_link();
    ESP_LOGI(TAG, "measuring; the result block follows and repeats every %u ms",
             static_cast<unsigned>(PRINT_PERIOD_MS));
    run_measurements();
    while (true) {
        print_results();
        vTaskDelay(pdMS_TO_TICKS(PRINT_PERIOD_MS));
    }
}
