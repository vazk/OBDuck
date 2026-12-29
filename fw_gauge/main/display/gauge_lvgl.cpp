// LVGL 9 on the Gauge's panel. DEVICE ONLY, UNVERIFIED ON HARDWARE - see the header.

#include "display/gauge_lvgl.hpp"

#include "display/board_pins.hpp"
#include "display/panel.hpp"
#include "display/touch_ft3168.hpp"

#include "obduck/gauge_render/fonts.hpp"
#include "obduck/gauge_render/renderer.hpp"
#include "obduck/gauge_ui/settings.hpp"

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lvgl.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <new>

namespace obduck_gauge {
namespace display {
namespace {

const char* TAG = "gauge.lvgl";

using obduck::gauge_ui::RenderPlan;
using obduck::gauge_ui::View;

// docs/03-hardware.md, in preference order: "two partial buffers of ~1/10 screen in
// INTERNAL SRAM, double-buffered, DMA to the panel. Beats a full framebuffer in PSRAM for a
// gauge UI, because PSRAM bandwidth - not memory size - is the constraint."
constexpr size_t PARTIAL_BUFFER_BYTES = board::PARTIAL_BUFFER_BYTES;

static_assert(board::PARTIAL_BUFFER_LINES * 10 <= board::PANEL_HEIGHT_PX + board::PARTIAL_BUFFER_LINES,
              "the buffer is meant to be about a tenth of the screen, not most of it");

// How long one transfer may take before the frame is abandoned. 37 KB at 40 MHz on four
// lines is about 2 ms; this only exists so a lost completion cannot hang the application.
constexpr uint32_t FLUSH_TIMEOUT_MS = 200;

// IdentifyGauge's text, in the compiled label face.
constexpr uint16_t IDENTIFY_FONT_PX = 24;

#ifdef CONFIG_OBDUCK_GAUGE_LVGL_PSRAM_KB
// The TrueType value fonts' caches (D-102) are LVGL allocations, made the first time a face is drawn
// at a value step and kept. LVGL's own pool is 40 KB of internal RAM, held to the widget tree, so
// PSRAM is added to it at boot. LVGL's TLSF refuses a pool larger than its largest block,
// 1 << ceil(log2(LV_MEM_SIZE)), 64 KB here, so the PSRAM goes in as pools of that size, as the font
// spike found on the board (tools/fonts/spike/main/font_spike_main.cpp). No one LVGL allocation
// can then exceed about 64 KB; a 140 px glyph's is about 15 KB.
constexpr size_t tlsf_largest_block(size_t pool_bytes) {
    size_t block = 1;
    while (block < pool_bytes) {
        block <<= 1;
    }
    return block;
}
constexpr size_t LVGL_PSRAM_POOL_BYTES = tlsf_largest_block(CONFIG_LV_MEM_SIZE);
constexpr size_t LVGL_PSRAM_BYTES = static_cast<size_t>(CONFIG_OBDUCK_GAUGE_LVGL_PSRAM_KB) * 1024u;
size_t g_lvgl_psram_bytes = 0;

// Adds up to LVGL_PSRAM_BYTES of PSRAM to LVGL's pool, once, right after lv_init(). Short of PSRAM,
// says so and carries on: a face LVGL then has no room for is not drawn (fonts.hpp).
void add_lvgl_psram_pools() {
    while (g_lvgl_psram_bytes + LVGL_PSRAM_POOL_BYTES <= LVGL_PSRAM_BYTES) {
        void* pool = heap_caps_malloc(LVGL_PSRAM_POOL_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (pool == nullptr) {
            break;
        }
        if (lv_mem_add_pool(pool, LVGL_PSRAM_POOL_BYTES) == nullptr) {
            heap_caps_free(pool);
            break;
        }
        g_lvgl_psram_bytes += LVGL_PSRAM_POOL_BYTES;
    }
    if (g_lvgl_psram_bytes < LVGL_PSRAM_BYTES) {
        ESP_LOGE(TAG, "only %u of %u B of PSRAM added to LVGL's pool: some value fonts may not be drawn",
                 static_cast<unsigned>(g_lvgl_psram_bytes), static_cast<unsigned>(LVGL_PSRAM_BYTES));
    }
}
#endif

lv_display_t* g_display = nullptr;
lv_indev_t* g_indev = nullptr;
uint8_t* g_buffer_a = nullptr;
uint8_t* g_buffer_b = nullptr;
SemaphoreHandle_t g_flush_done = nullptr;

// The renderer: about 75 KB of scenes and primitive lists, placed in PSRAM once at boot. Nothing
// in it is DMA'd; LVGL reads it from the draw callbacks.
obduck::gauge_render::GaugeRenderer* g_renderer = nullptr;
char g_notice_text[64] = {};
bool g_built_in = false;
// The Gauge's brightness level (DCS 0x51, 0 to 255), the active layout's, and the level last
// sent to the panel, which panel_init() set to the built-in default; -1 once a send has failed,
// so the next view sends again.
uint8_t g_brightness_level = board::DEFAULT_BRIGHTNESS;
int16_t g_panel_level = board::DEFAULT_BRIGHTNESS;
// IdentifyGauge's pattern, made the first time it is shown and then only hidden and shown.
lv_obj_t* g_identify = nullptr;
lv_obj_t* g_identify_code = nullptr;

int64_t g_refresh_started_us = 0;
bool g_refresh_flushed = false;
uint32_t g_window_frames = 0;
uint64_t g_window_total_us = 0;
uint32_t g_window_worst_us = 0;
uint32_t g_window_flush_timeouts = 0;
uint64_t g_window_pixels = 0;

DisplayAction g_pending_action = DisplayAction::NONE;

// Runs in the SPI ISR. It touches nothing but a semaphore, deliberately: LVGL's own code is in
// flash, and the moment anything in this application writes to flash with the cache off, an
// ISR that calls into LVGL is a crash.
//
// It must also yield itself. esp_lcd's SPI IO ignores this callback's return value, so without
// the yield the task waiting in flush_wait() runs only at the next FreeRTOS tick. At 100 Hz that
// cost 10 ms per chunk, whatever its size: a full-screen frame took about 100 ms, when the link
// carries one in 22 ms (GV6's board run, rollout/execution/gv6-font-spike.md).
bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*, void*) {
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(g_flush_done, &woken);
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
    return woken == pdTRUE;
}

// Starts the transfer and returns with it in flight. LVGL then renders the next chunk into the
// other partial buffer, and calls flush_wait() only when it needs this one back, so drawing
// and sending overlap. Waiting here instead made every frame the sum of the two.
void flush_callback(lv_display_t* display, const lv_area_t* area, uint8_t* pixels) {
    // LVGL 9 gives RGB565 in native byte order; the panel wants big-endian over the wire.
    lv_draw_sw_rgb565_swap(pixels, lv_area_get_size(area));
    g_window_pixels += lv_area_get_size(area);

    // A completion left over from a transfer that timed out must not satisfy the next wait.
    xSemaphoreTake(g_flush_done, 0);

    const esp_err_t status = esp_lcd_panel_draw_bitmap(panel_handle(), area->x1, area->y1,
                                                       area->x2 + 1, area->y2 + 1, pixels);
    g_refresh_flushed = true;
    if (status != ESP_OK) {
        ESP_LOGE(TAG, "draw_bitmap failed: %s", esp_err_to_name(status));
        // Nothing is in flight, so there is nothing for flush_wait() to wait for.
        lv_display_flush_ready(display);
    }
}

// LVGL's wait for the transfer above. It runs on the rendering task, never in the SPI ISR,
// which is what keeps LVGL's flash-resident code out of interrupt context while provisioning
// writes flash. A flash erase can hold the ISR off for longer than the timeout; that frame is
// then counted, and the next transfer queues behind the late one in the SPI driver.
void flush_wait(lv_display_t*) {
    if (xSemaphoreTake(g_flush_done, pdMS_TO_TICKS(FLUSH_TIMEOUT_MS)) != pdTRUE) {
        // Counted, and reported on the status line. Logging each one would flood the console
        // at frame rate in exactly the situation the owner is trying to diagnose.
        g_window_flush_timeouts++;
    }
}

// Both controllers need column and row addresses on even boundaries: start even, end odd. The
// vendor's demo rounds every area the same way, and so must anything that sends a partial
// region, or the panel's window and the pixels sent disagree.
void on_invalidate_area(lv_event_t* event) {
    lv_area_t* area = static_cast<lv_area_t*>(lv_event_get_param(event));
    area->x1 &= ~static_cast<int32_t>(1);
    area->y1 &= ~static_cast<int32_t>(1);
    area->x2 |= 1;
    area->y2 |= 1;
}

void on_refresh_start(lv_event_t*) {
    g_refresh_started_us = esp_timer_get_time();
    g_refresh_flushed = false;
}

void on_refresh_ready(lv_event_t*) {
    // LVGL raises these on idle refreshes too. Counting those would average real frames with
    // empty ones and report a frame time that says nothing.
    if (!g_refresh_flushed) {
        return;
    }
    const uint32_t elapsed_us = static_cast<uint32_t>(esp_timer_get_time() - g_refresh_started_us);
    g_window_frames++;
    g_window_total_us += elapsed_us;
    if (elapsed_us > g_window_worst_us) {
        g_window_worst_us = elapsed_us;
    }
}

void touch_read_callback(lv_indev_t*, lv_indev_data_t* data) {
    uint16_t x = 0;
    uint16_t y = 0;
    if (touch_read(x, y)) {
        data->point.x = x;
        data->point.y = y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

uint32_t lvgl_millis() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

// The touch events below only recognise and queue; what an input means is gauge_ui's
// SettingsMode's (D-104, docs/10-display-ui.md § Interaction model): outside settings mode a
// horizontal swipe changes views and a long press opens settings mode, and a tap does nothing,
// because "a tap is what happens when you brush the screen over a bump". LVGL 9 recognises the
// swipes, the long press and the short click, so no recogniser is written here; PressInputs keeps
// it to one input a press. Nothing here sends anything anywhere: a view change is local and
// instant, and a Gauge never turns an input event into a Hub stream/log/plan mutation (PROJECT.md
// invariant 12 and the Gauge's permissions).
obduck::gauge_ui::PressInputs g_press;
int32_t g_pending_x = 0;
int32_t g_pending_y = 0;

void queue_press_event(obduck::gauge_ui::PressEvent event) {
    lv_indev_t* indev = lv_indev_active();
    obduck::gauge_ui::TouchInput input = obduck::gauge_ui::TouchInput::TAP_ELSEWHERE;
    if (!g_press.on(event, indev != nullptr && lv_indev_get_press_moved(indev), input)) {
        return;
    }
    switch (input) {
        case obduck::gauge_ui::TouchInput::SWIPE_LEFT: g_pending_action = DisplayAction::SWIPE_LEFT; break;
        case obduck::gauge_ui::TouchInput::SWIPE_RIGHT: g_pending_action = DisplayAction::SWIPE_RIGHT; break;
        case obduck::gauge_ui::TouchInput::SWIPE_UP: g_pending_action = DisplayAction::SWIPE_UP; break;
        case obduck::gauge_ui::TouchInput::SWIPE_DOWN: g_pending_action = DisplayAction::SWIPE_DOWN; break;
        case obduck::gauge_ui::TouchInput::LONG_PRESS: g_pending_action = DisplayAction::LONG_PRESS; break;
        case obduck::gauge_ui::TouchInput::TAP_ON_BUTTON:
        case obduck::gauge_ui::TouchInput::TAP_ELSEWHERE: g_pending_action = DisplayAction::TAP; break;
    }
    lv_point_t point = {0, 0};
    if (indev != nullptr) {
        lv_indev_get_point(indev, &point);
    }
    g_pending_x = point.x;
    g_pending_y = point.y;
}

void on_pressed(lv_event_t*) {
    queue_press_event(obduck::gauge_ui::PressEvent::PRESSED);
}

void on_gesture(lv_event_t*) {
    switch (lv_indev_get_gesture_dir(lv_indev_active())) {
        case LV_DIR_LEFT: queue_press_event(obduck::gauge_ui::PressEvent::SWIPE_LEFT); break;
        case LV_DIR_RIGHT: queue_press_event(obduck::gauge_ui::PressEvent::SWIPE_RIGHT); break;
        case LV_DIR_TOP: queue_press_event(obduck::gauge_ui::PressEvent::SWIPE_UP); break;
        case LV_DIR_BOTTOM: queue_press_event(obduck::gauge_ui::PressEvent::SWIPE_DOWN); break;
        default: break;
    }
}

void on_long_press(lv_event_t*) {
    queue_press_event(obduck::gauge_ui::PressEvent::LONG_PRESSED);
}

// LVGL sends it on a release before the long press, a swipe's included: PressInputs drops those.
void on_short_click(lv_event_t*) {
    queue_press_event(obduck::gauge_ui::PressEvent::SHORT_RELEASED);
}

// Sends the panel the Gauge's level under the view's cap: a light face gets a share of the
// level (docs/18 "Panel rules"). A command only when the level changes, at a view build.
void apply_brightness() {
    const uint8_t level =
        obduck::gauge_render::capped_panel_level(g_brightness_level, g_renderer->brightness_cap_percent());
    if (level == g_panel_level) {
        return;
    }
    const esp_err_t status = panel_set_brightness(level);
    if (status != ESP_OK) {
        ESP_LOGW(TAG, "brightness %u not sent: %s", static_cast<unsigned>(level), esp_err_to_name(status));
        g_panel_level = -1;
        return;
    }
    g_panel_level = level;
    ESP_LOGI(TAG, "panel brightness %u of 255 (level %u, cap %u%%)", static_cast<unsigned>(level),
             static_cast<unsigned>(g_brightness_level), static_cast<unsigned>(g_renderer->brightness_cap_percent()));
}

void set_text(lv_obj_t* label, const char* text) {
    // Setting a label invalidates it even when the text is the same.
    if (label != nullptr && std::strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

}  // namespace

esp_err_t lvgl_init() {
    if (g_display != nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    // The panel comes first, and alone, so a controller this firmware will not drive stops
    // here with nothing allocated and nothing sent.
    PanelIdentity identity;
    const esp_err_t identify_status = panel_identify(identity);
    if (identify_status != ESP_OK) {
        return identify_status;
    }

    g_flush_done = xSemaphoreCreateBinary();
    if (g_flush_done == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    const esp_err_t panel_status = panel_init(identity, on_color_trans_done, nullptr);
    if (panel_status != ESP_OK) {
        return panel_status;
    }

    lv_init();
    lv_tick_set_cb(lvgl_millis);
#ifdef CONFIG_OBDUCK_GAUGE_LVGL_PSRAM_KB
    add_lvgl_psram_pools();
#endif

    // MALLOC_CAP_INTERNAL is the whole point: PSRAM would be larger and slower, and the
    // gauge is bandwidth bound.
    g_buffer_a = static_cast<uint8_t*>(
        heap_caps_malloc(PARTIAL_BUFFER_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    g_buffer_b = static_cast<uint8_t*>(
        heap_caps_malloc(PARTIAL_BUFFER_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    if (g_buffer_a == nullptr || g_buffer_b == nullptr) {
        ESP_LOGE(TAG, "no internal SRAM for two %u-byte partial buffers",
                 static_cast<unsigned>(PARTIAL_BUFFER_BYTES));
        return ESP_ERR_NO_MEM;
    }

    // The renderer's scenes and lists, once, in PSRAM: internal RAM is the Gauge's scarcest
    // resource, and the draw callbacks read them at a few KB a frame.
    void* memory = heap_caps_malloc(sizeof(obduck::gauge_render::GaugeRenderer), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (memory == nullptr) {
        ESP_LOGE(TAG, "no PSRAM for the renderer (%u B)",
                 static_cast<unsigned>(sizeof(obduck::gauge_render::GaugeRenderer)));
        return ESP_ERR_NO_MEM;
    }
    g_renderer = new (memory) obduck::gauge_render::GaugeRenderer();

    g_display = lv_display_create(board::PANEL_WIDTH_PX, board::PANEL_HEIGHT_PX);
    if (g_display == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_color_format(g_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(g_display, flush_callback);
    lv_display_set_flush_wait_cb(g_display, flush_wait);
    lv_display_set_buffers(g_display, g_buffer_a, g_buffer_b, PARTIAL_BUFFER_BYTES,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_add_event_cb(g_display, on_invalidate_area, LV_EVENT_INVALIDATE_AREA, nullptr);
    lv_display_add_event_cb(g_display, on_refresh_start, LV_EVENT_REFR_START, nullptr);
    lv_display_add_event_cb(g_display, on_refresh_ready, LV_EVENT_REFR_READY, nullptr);

    const esp_err_t touch_init_status = touch_init();
    if (touch_init_status != ESP_OK) {
        ESP_LOGE(TAG, "touch unavailable (%s): the display keeps running without it",
                 esp_err_to_name(touch_init_status));
    }

    g_indev = lv_indev_create();
    lv_indev_set_type(g_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(g_indev, touch_read_callback);
    lv_indev_set_display(g_indev, g_display);

    ESP_LOGI(TAG, "LVGL up: 2 x %u B partial buffers in internal SRAM (a full frame would be "
                  "%u B), renderer %u B in PSRAM",
             static_cast<unsigned>(PARTIAL_BUFFER_BYTES),
             static_cast<unsigned>(board::PANEL_WIDTH_PX) * board::PANEL_HEIGHT_PX * 2u,
             static_cast<unsigned>(sizeof(obduck::gauge_render::GaugeRenderer)));
#ifdef CONFIG_OBDUCK_GAUGE_LVGL_PSRAM_KB
    ESP_LOGI(TAG, "value fonts: TrueType, LVGL's pool %u B internal and %u B of PSRAM in %u B pools",
             static_cast<unsigned>(CONFIG_LV_MEM_SIZE), static_cast<unsigned>(g_lvgl_psram_bytes),
             static_cast<unsigned>(LVGL_PSRAM_POOL_BYTES));
#else
    ESP_LOGI(TAG, "value fonts: compiled bitmaps, rounded_ring's four faces; no PSRAM in LVGL's pool");
#endif
    return ESP_OK;
}

esp_err_t lvgl_build_view(const View& view,
                          const obduck::gauge_ui::GaugeStyle* const (&widget_styles)[obduck::gauge_ui::MAX_WIDGETS_PER_VIEW]) {
    if (g_display == nullptr || g_renderer == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    lv_obj_t* screen = lv_display_get_screen_active(g_display);
    // True black behind the round panel's corners. Free on OLED, and it costs no power
    // (docs/10-display-ui.md's burn-in list).
    lv_obj_set_style_bg_color(screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_scrollable(screen, false);

    if (!g_renderer->build_view(screen, view, widget_styles)) {
        return ESP_FAIL;
    }
    lv_obj_t* root = g_renderer->root();
    // A root that could scroll would consume the drag before it became a gesture, and one
    // that bubbled gestures would hand them to the screen, where nothing is listening.
    lv_obj_set_scrollable(root, false);
    lv_obj_set_gesture_bubble(root, false);
    lv_obj_add_event_cb(root, on_pressed, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(root, on_gesture, LV_EVENT_GESTURE, nullptr);
    lv_obj_add_event_cb(root, on_long_press, LV_EVENT_LONG_PRESSED, nullptr);
    lv_obj_add_event_cb(root, on_short_click, LV_EVENT_SHORT_CLICKED, nullptr);
    apply_brightness();

    ESP_LOGI(TAG, "view built: %u widgets, brightness cap %u%%", static_cast<unsigned>(view.widget_count),
             static_cast<unsigned>(g_renderer->brightness_cap_percent()));
    return ESP_OK;
}

void lvgl_set_notice(const char* text) {
    std::snprintf(g_notice_text, sizeof(g_notice_text), "%s", text == nullptr ? "" : text);
}

void lvgl_set_built_in(bool built_in) {
    g_built_in = built_in;
}

void lvgl_show_identify(const char* code) {
    if (g_display == nullptr) {
        return;
    }
    if (g_identify == nullptr) {
        const lv_font_t* font = obduck::gauge_render::compiled_label_font(IDENTIFY_FONT_PX);
        // The top layer is above every screen and outlives lvgl_build_view()'s rebuilds.
        g_identify = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(g_identify);
        lv_obj_set_size(g_identify, board::PANEL_WIDTH_PX, board::PANEL_HEIGHT_PX);
        lv_obj_set_pos(g_identify, 0, 0);
        // Opaque black: nothing of the view beneath, and no value, shows through.
        lv_obj_set_style_bg_color(g_identify, lv_color_black(), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(g_identify, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_clickable(g_identify, false);
        lv_obj_set_scrollable(g_identify, false);

        // The ring, inset from the round panel's edge.
        constexpr int32_t RING_INSET_PX = 40;
        constexpr int32_t RING_WIDTH_PX = 14;
        lv_obj_t* ring = lv_obj_create(g_identify);
        lv_obj_remove_style_all(ring);
        lv_obj_set_size(ring, board::PANEL_WIDTH_PX - (2 * RING_INSET_PX),
                        board::PANEL_HEIGHT_PX - (2 * RING_INSET_PX));
        lv_obj_center(ring);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        lv_obj_set_style_border_width(ring, RING_WIDTH_PX, LV_PART_MAIN);
        lv_obj_set_style_border_color(ring, lv_color_white(), LV_PART_MAIN);
        lv_obj_set_style_border_opa(ring, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_clickable(ring, false);

        lv_obj_t* word = lv_label_create(g_identify);
        lv_obj_set_style_text_font(word, font, LV_PART_MAIN);
        lv_obj_set_style_text_color(word, lv_color_white(), LV_PART_MAIN);
        lv_label_set_text(word, "IDENTIFY");
        lv_obj_align(word, LV_ALIGN_CENTER, 0, -20);

        g_identify_code = lv_label_create(g_identify);
        lv_obj_set_style_text_font(g_identify_code, font, LV_PART_MAIN);
        lv_obj_set_style_text_color(g_identify_code, lv_color_white(), LV_PART_MAIN);
        lv_obj_align(g_identify_code, LV_ALIGN_CENTER, 0, 20);
    }
    set_text(g_identify_code, code == nullptr ? "" : code);
    lv_obj_set_hidden(g_identify, false);
    ESP_LOGI(TAG, "identify pattern shown: %s", code == nullptr ? "" : code);
}

void lvgl_hide_identify() {
    if (g_identify != nullptr) {
        lv_obj_set_hidden(g_identify, true);
        ESP_LOGI(TAG, "identify pattern hidden");
    }
}

void lvgl_apply(const RenderPlan& plan, const char* reason, const obduck::gauge_render::SettingsScreen* settings) {
    if (g_renderer == nullptr) {
        return;
    }
    obduck::gauge_render::ApplyOptions options;
    options.reason = reason;
    options.settings = settings;
    options.built_in_notice = g_built_in;
    options.notice = g_notice_text;
    g_renderer->apply(plan, options);
}

uint8_t lvgl_brightness_cap_percent() {
    return g_renderer == nullptr ? 100 : g_renderer->brightness_cap_percent();
}

void lvgl_set_brightness_level(uint8_t level) {
    g_brightness_level = level;
}

bool lvgl_take_action(DisplayAction& action_out, int32_t& x_out, int32_t& y_out) {
    if (g_pending_action == DisplayAction::NONE) {
        return false;
    }
    action_out = g_pending_action;
    x_out = g_pending_x;
    y_out = g_pending_y;
    g_pending_action = DisplayAction::NONE;
    return true;
}

bool lvgl_pool_usage(PoolUsage& usage_out) {
#if LV_USE_STDLIB_MALLOC == LV_STDLIB_BUILTIN
    lv_mem_monitor_t monitor;
    lv_mem_monitor(&monitor);
    usage_out.total = static_cast<uint32_t>(monitor.total_size);
    usage_out.used = static_cast<uint32_t>(monitor.total_size - monitor.free_size);
    usage_out.peak = static_cast<uint32_t>(monitor.max_used);
    return true;
#else
    (void)usage_out;
    return false;
#endif
}

uint32_t lvgl_tick() {
    return lv_timer_handler();
}

void lvgl_take_stats(DisplayStats& stats_out) {
    stats_out.frames = g_window_frames;
    stats_out.average_us =
        g_window_frames == 0 ? 0 : static_cast<uint32_t>(g_window_total_us / g_window_frames);
    stats_out.worst_us = g_window_worst_us;
    stats_out.flush_timeouts = g_window_flush_timeouts;
    stats_out.pixels_per_frame =
        g_window_frames == 0 ? 0 : static_cast<uint32_t>(g_window_pixels / g_window_frames);

    g_window_frames = 0;
    g_window_total_us = 0;
    g_window_worst_us = 0;
    g_window_flush_timeouts = 0;
    g_window_pixels = 0;
}

}  // namespace display
}  // namespace obduck_gauge
