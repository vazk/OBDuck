// LVGL 9 rendering. DEVICE ONLY, UNVERIFIED ON HARDWARE - see the header.

#include "display/gauge_lvgl.hpp"

#include "display/board_pins.hpp"
#include "display/panel.hpp"
#include "display/touch_ft3168.hpp"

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

namespace obduck_gauge {
namespace display {
namespace {

const char* TAG = "gauge.lvgl";

using obduck::gauge_ui::Channel;
using obduck::gauge_ui::MAX_WIDGETS_PER_VIEW;
using obduck::gauge_ui::GaugeColors;
using obduck::gauge_ui::RenderPlan;
using obduck::gauge_ui::ScreenState;
using obduck::gauge_ui::View;
using obduck::gauge_ui::WidgetKind;
using obduck::gauge_ui::WidgetState;

// docs/03-hardware.md, in preference order: "two partial buffers of ~1/10 screen in
// INTERNAL SRAM, double-buffered, DMA to the panel. Beats a full framebuffer in PSRAM for a
// gauge UI, because PSRAM bandwidth - not memory size - is the constraint."
constexpr size_t PARTIAL_BUFFER_BYTES = board::PARTIAL_BUFFER_BYTES;

static_assert(board::PARTIAL_BUFFER_LINES * 10 <= board::PANEL_HEIGHT_PX + board::PARTIAL_BUFFER_LINES,
              "the buffer is meant to be about a tenth of the screen, not most of it");

// How long one transfer may take before the frame is abandoned. 37 KB at 40 MHz on four
// lines is about 2 ms; this only exists so a lost completion cannot hang the application.
constexpr uint32_t FLUSH_TIMEOUT_MS = 200;

// What a widget of a kind this drawing does not have shows, beside its label. GV7 draws them.
const char* const NOT_YET_TEXT = "NOT YET";

lv_display_t* g_display = nullptr;
lv_indev_t* g_indev = nullptr;
uint8_t* g_buffer_a = nullptr;
uint8_t* g_buffer_b = nullptr;
SemaphoreHandle_t g_flush_done = nullptr;

// One container per view. The burn-in shift moves this, not the widgets.
lv_obj_t* g_root = nullptr;
lv_obj_t* g_status_label = nullptr;
const char* g_shown_status = nullptr;
// Whether the widgets are hidden behind a screen-wide status.
bool g_widgets_hidden = false;
// The 466 px round panel: a label this wide fits its centre band, and the notice's width fits
// the chord NOTICE_LABEL_INSET above the bottom edge.
constexpr int32_t STATUS_LABEL_WIDTH = 360;
constexpr int32_t NOTICE_LABEL_WIDTH = 240;
constexpr int32_t NOTICE_LABEL_INSET = 36;
// One line at the foot of the screen: the provisioned dictionary's hash, or why there is none.
lv_obj_t* g_notice_label = nullptr;
char g_notice_text[64] = {};
int8_t g_shown_shift_x = 0;
int8_t g_shown_shift_y = 0;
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

struct WidgetObjects {
    lv_obj_t* container = nullptr;
    // DIAL, BAR and LAMP draw through this; NUMBER and the placeholders leave it null.
    lv_obj_t* indicator = nullptr;
    lv_obj_t* value_label = nullptr;
    lv_obj_t* unit_label = nullptr;
    lv_obj_t* name_label = nullptr;
    WidgetKind kind = WidgetKind::NUMBER;
    float range_min = 0.0f;
    float range_max = 1.0f;
    uint8_t decimals = 0;
    // dual, columns, gforce, strip and xy: their label and NOT_YET_TEXT until GV7 draws them.
    bool placeholder = false;
    bool palette_applied = false;
    // The indicator opacity last set, or -1 before the first. See set_indicator_opa().
    int16_t indicator_opa = -1;
    WidgetState palette_state = WidgetState::BLOCKED;
    GaugeColors palette_colors;
};

WidgetObjects g_widgets[MAX_WIDGETS_PER_VIEW];
uint8_t g_widget_count = 0;
DisplayAction g_pending_action = DisplayAction::NONE;

// Runs in the SPI ISR. It touches nothing but a semaphore, deliberately: LVGL's own code is in
// flash, and the moment anything in this application writes to flash with the cache off, an
// ISR that calls into LVGL is a crash.
bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*, void*) {
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(g_flush_done, &woken);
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

void on_gesture(lv_event_t* event) {
    // docs/10-display-ui.md: horizontal swipe is next/previous view, and it needs no aiming.
    // Long-press opens the menu because "a tap is what happens when you brush the screen
    // over a bump". LVGL 9 recognises both, so no recogniser is written here.
    //
    // A view change is LOCAL and INSTANT: docs/10 says never round-trip a local view change
    // through device A. Nothing in this handler sends anything anywhere, and a Gauge never
    // turns an input event into a Hub stream/log/plan mutation (PROJECT.md invariant 12 and
    // the Gauge's permissions).
    const lv_dir_t direction = lv_indev_get_gesture_dir(lv_indev_active());
    switch (direction) {
        case LV_DIR_LEFT:
            g_pending_action = DisplayAction::NEXT_VIEW;
            break;
        case LV_DIR_RIGHT:
            g_pending_action = DisplayAction::PREVIOUS_VIEW;
            break;
        default:
            break;
    }
    (void)event;
}

void on_long_press(lv_event_t* event) {
    // A tap has no global meaning: it is too easy to trigger accidentally while driving.
    // Only LVGL's explicit long-press event requests the shallow device menu.
    g_pending_action = DisplayAction::OPEN_MENU;
    (void)event;
}

void set_widget_text(lv_obj_t* label, const char* text) {
    // Setting a label invalidates it even when the text is the same, which would repaint every
    // label of a dirty widget on every tick.
    if (label != nullptr && std::strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

// Setting a style invalidates the whole object, so the indicator's opacity is set only when
// it changes. Setting it on every value repainted a dial's entire square each frame, about
// half the screen, where the needle's few degrees were all that had moved.
void set_indicator_opa(WidgetObjects& objects, lv_opa_t opa) {
    if (objects.indicator == nullptr || objects.indicator_opa == static_cast<int16_t>(opa)) {
        return;
    }
    objects.indicator_opa = static_cast<int16_t>(opa);
    lv_obj_set_style_opa(objects.indicator, opa, LV_PART_INDICATOR);
}

void render_no_value(WidgetObjects& objects, const char* text) {
    // Never a frozen last reading. The indicator is driven to its floor and the number is
    // replaced outright, so nothing on screen can be mistaken for a live value.
    if (objects.indicator != nullptr) {
        if (objects.kind == WidgetKind::DIAL) {
            lv_arc_set_value(objects.indicator, 0);
        } else {
            lv_bar_set_value(objects.indicator, 0, LV_ANIM_OFF);
        }
    }
    set_indicator_opa(objects, LV_OPA_30);
    set_widget_text(objects.value_label, text);
}

int32_t scale_to_indicator(const WidgetObjects& objects, float value) {
    const float span = objects.range_max - objects.range_min;
    if (span <= 0.0f) {
        return 0;
    }
    float fraction = (value - objects.range_min) / span;
    fraction = fraction < 0.0f ? 0.0f : (fraction > 1.0f ? 1.0f : fraction);
    return static_cast<int32_t>(fraction * 1000.0f);
}

lv_color_t rgb_color(uint32_t rgb) {
    return lv_color_hex(rgb & 0xFFFFFFu);
}

lv_color_t widget_state_color(const GaugeColors& colors, WidgetState state) {
    switch (state) {
        case WidgetState::VALUE:
            return rgb_color(colors.accent_rgb);
        case WidgetState::NO_DATA:
            return rgb_color(colors.warning_rgb);
        case WidgetState::UNAVAILABLE:
        case WidgetState::BLOCKED:
            return rgb_color(colors.muted_rgb);
    }
    return rgb_color(colors.muted_rgb);
}

bool same_colors(const GaugeColors& a, const GaugeColors& b) {
    return a.background_rgb == b.background_rgb && a.foreground_rgb == b.foreground_rgb &&
           a.accent_rgb == b.accent_rgb && a.warning_rgb == b.warning_rgb &&
           a.muted_rgb == b.muted_rgb && a.track_rgb == b.track_rgb &&
           a.accent2_rgb == b.accent2_rgb;
}

// The kinds this simple drawing has. The other five are GV7's, from the plan's channels.
bool drawn_kind(WidgetKind kind) {
    return kind == WidgetKind::DIAL || kind == WidgetKind::NUMBER || kind == WidgetKind::BAR ||
           kind == WidgetKind::LAMP;
}

void apply_palette(WidgetObjects& objects, const obduck::gauge_ui::WidgetRender& render) {
    // Setting a style invalidates the whole object. A dial marked dirty by its needle must
    // repaint the needle, not the 350 px square around it, so this runs only when the colours
    // or the state actually changed.
    if (objects.palette_applied && objects.palette_state == render.state &&
        same_colors(objects.palette_colors, render.colors)) {
        return;
    }
    objects.palette_applied = true;
    objects.palette_state = render.state;
    objects.palette_colors = render.colors;

    // Format 2's seven colour roles onto this simple drawing, until the compiled styles draw
    // them (GV7): background behind the widget, foreground for the value, muted for the label
    // and unit, accent for a live indicator and warning for NO DATA, track behind the
    // indicator. accent2 has nothing to colour here yet.
    const GaugeColors& colors = render.colors;
    lv_obj_set_style_bg_color(objects.container, rgb_color(colors.background_rgb), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(objects.container, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_text_color(objects.value_label, rgb_color(colors.foreground_rgb), LV_PART_MAIN);
    lv_obj_set_style_text_color(objects.unit_label, rgb_color(colors.muted_rgb), LV_PART_MAIN);
    lv_obj_set_style_text_color(objects.name_label, rgb_color(colors.muted_rgb), LV_PART_MAIN);

    if (objects.indicator == nullptr) {
        return;
    }
    const lv_color_t state_color = widget_state_color(colors, render.state);
    // The track is the style's own opaque colour, so repainting it needs no alpha blending.
    if (objects.kind == WidgetKind::DIAL) {
        lv_obj_set_style_arc_color(objects.indicator, rgb_color(colors.track_rgb), LV_PART_MAIN);
        lv_obj_set_style_arc_color(objects.indicator, state_color, LV_PART_INDICATOR);
    } else {
        lv_obj_set_style_bg_color(objects.indicator, rgb_color(colors.track_rgb), LV_PART_MAIN);
        lv_obj_set_style_bg_color(objects.indicator, state_color, LV_PART_INDICATOR);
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
                  "%u B)",
             static_cast<unsigned>(PARTIAL_BUFFER_BYTES),
             static_cast<unsigned>(board::PANEL_WIDTH_PX) * board::PANEL_HEIGHT_PX * 2u);
    return ESP_OK;
}

esp_err_t lvgl_build_view(const View& view) {
    if (g_display == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    lv_obj_t* screen = lv_display_get_screen_active(g_display);
    if (g_root != nullptr) {
        // Deleted whole, never patched: a half-replaced view is the staged-object failure
        // invariant 14 forbids, on screen instead of in flash.
        lv_obj_delete(g_root);
        g_root = nullptr;
    }
    for (std::size_t index = 0; index < MAX_WIDGETS_PER_VIEW; index++) {
        g_widgets[index] = WidgetObjects();
    }
    g_widget_count = 0;
    g_status_label = nullptr;
    g_shown_status = nullptr;
    g_widgets_hidden = false;
    g_notice_label = nullptr;

    // True black background. Free on OLED, and it costs no power (docs/10-display-ui.md's
    // burn-in list).
    lv_obj_set_style_bg_color(screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_scrollable(screen, false);

    g_root = lv_obj_create(screen);
    lv_obj_remove_style_all(g_root);
    lv_obj_set_size(g_root, board::PANEL_WIDTH_PX, board::PANEL_HEIGHT_PX);
    lv_obj_set_pos(g_root, g_shown_shift_x, g_shown_shift_y);
    // A root that could scroll would consume the drag before it became a gesture, and one
    // that bubbled gestures would hand them to the screen, where nothing is listening.
    lv_obj_set_scrollable(g_root, false);
    lv_obj_set_gesture_bubble(g_root, false);
    lv_obj_add_event_cb(g_root, on_gesture, LV_EVENT_GESTURE, nullptr);
    lv_obj_add_event_cb(g_root, on_long_press, LV_EVENT_LONG_PRESSED, nullptr);

    for (uint8_t index = 0; index < view.widget_count; index++) {
        const obduck::gauge_ui::Widget& widget = view.widgets[index];
        // This simple drawing reads each widget's channel 0. A validated view gives every widget
        // one.
        static const Channel NO_CHANNEL;
        const Channel* found = view.channel(index, 0);
        const Channel& channel = found == nullptr ? NO_CHANNEL : *found;
        WidgetObjects& objects = g_widgets[index];
        objects.kind = widget.kind;
        // A lamp's channel has no scale (docs/14): off is 0 and on is 1.
        const bool lamp = widget.kind == WidgetKind::LAMP;
        objects.range_min = lamp ? 0.0f : channel.minimum;
        objects.range_max = lamp ? 1.0f : channel.maximum;
        objects.decimals = channel.decimals;
        objects.placeholder = !drawn_kind(widget.kind);

        objects.container = lv_obj_create(g_root);
        lv_obj_remove_style_all(objects.container);
        lv_obj_set_pos(objects.container, widget.x, widget.y);
        lv_obj_set_size(objects.container, widget.width, widget.height);
        // Input lands on the root, so a press anywhere is a gesture or a long press.
        lv_obj_set_clickable(objects.container, false);
        lv_obj_set_scrollable(objects.container, false);

        switch (widget.kind) {
            case WidgetKind::DIAL:
                objects.indicator = lv_arc_create(objects.container);
                lv_obj_set_size(objects.indicator, widget.width, widget.height);
                lv_arc_set_range(objects.indicator, 0, 1000);
                lv_arc_set_bg_angles(objects.indicator, 135, 45);
                lv_obj_set_clickable(objects.indicator, false);
                lv_obj_set_style_opa(objects.indicator, LV_OPA_TRANSP, LV_PART_KNOB);
                // A tenth of the dial's width: the theme's default was too thin to read at a
                // glance (owner, 2026-12-22).
                lv_obj_set_style_arc_width(objects.indicator, widget.width / 10, LV_PART_MAIN);
                lv_obj_set_style_arc_width(objects.indicator, widget.width / 10, LV_PART_INDICATOR);
                lv_obj_set_style_arc_rounded(objects.indicator, true, LV_PART_INDICATOR);
                break;
            case WidgetKind::BAR:
                objects.indicator = lv_bar_create(objects.container);
                lv_obj_set_size(objects.indicator, widget.width, widget.height / 4);
                lv_bar_set_range(objects.indicator, 0, 1000);
                lv_obj_set_clickable(objects.indicator, false);
                break;
            case WidgetKind::LAMP:
                objects.indicator = lv_bar_create(objects.container);
                lv_obj_set_size(objects.indicator, widget.height / 2, widget.height / 2);
                // Same 0..1000 indicator range as the others, so scale_to_indicator() is
                // the only place that knows how a value becomes a position.
                lv_bar_set_range(objects.indicator, 0, 1000);
                lv_obj_set_clickable(objects.indicator, false);
                break;
            case WidgetKind::NUMBER:
            case WidgetKind::DUAL:
            case WidgetKind::COLUMNS:
            case WidgetKind::GFORCE:
            case WidgetKind::STRIP:
            case WidgetKind::XY:
                break;
        }

        objects.value_label = lv_label_create(objects.container);
        lv_obj_center(objects.value_label);
        // The default 14 px font is about 1.1 mm tall on this panel: too small to read "NO
        // DATA" at the distance the panel will be judged from.
        lv_obj_set_style_text_font(objects.value_label, &lv_font_montserrat_24, LV_PART_MAIN);
        lv_label_set_text(objects.value_label, objects.placeholder ? NOT_YET_TEXT : "--");

        objects.unit_label = lv_label_create(objects.container);
        lv_obj_align(objects.unit_label, LV_ALIGN_BOTTOM_MID, 0, 0);
        // Static chrome is dimmed by its colour, the style's muted one, and not again by
        // opacity: the two together left the labels under 40% grey and barely readable.
        lv_label_set_text(objects.unit_label, "");

        objects.name_label = lv_label_create(objects.container);
        lv_obj_align(objects.name_label, LV_ALIGN_TOP_MID, 0, 0);
        lv_label_set_text(objects.name_label, channel.label);

        // flags carry the user's choices and have no default: 0 shows neither value nor label
        // (docs/14). A number has nothing else to show, so its value stays; a placeholder
        // always says what it is.
        const bool show_label = objects.placeholder ||
                                (widget.flags & obduck::gauge_ui::WIDGET_FLAG_SHOW_LABEL) != 0;
        const bool show_value = objects.placeholder || widget.kind == WidgetKind::NUMBER ||
                                (widget.flags & obduck::gauge_ui::WIDGET_FLAG_SHOW_VALUE) != 0;
        lv_obj_set_hidden(objects.name_label, !show_label);
        lv_obj_set_hidden(objects.value_label, !show_value);
        lv_obj_set_hidden(objects.unit_label, !show_value || objects.placeholder);

        g_widget_count++;
    }

    // The one screen-wide status: large, centred, wrapped inside the round panel.
    g_status_label = lv_label_create(g_root);
    lv_obj_set_width(g_status_label, STATUS_LABEL_WIDTH);
    lv_label_set_long_mode(g_status_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(g_status_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_center(g_status_label);
    lv_obj_set_style_text_font(g_status_label, &lv_font_montserrat_40, LV_PART_MAIN);
    lv_obj_set_style_text_color(g_status_label, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_clickable(g_status_label, false);
    lv_obj_set_hidden(g_status_label, true);

    // The default 14 px font, in the muted bottom band, so it reads as information and not as a
    // value. The text survives a rebuild.
    // Wrapped to a width the circle still has at that height, so a long notice grows upward
    // instead of running off the panel's edge.
    g_notice_label = lv_label_create(g_root);
    lv_obj_set_width(g_notice_label, NOTICE_LABEL_WIDTH);
    lv_label_set_long_mode(g_notice_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(g_notice_label, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(g_notice_label, LV_ALIGN_BOTTOM_MID, 0, -NOTICE_LABEL_INSET);
    lv_obj_set_style_text_color(g_notice_label, lv_color_make(0xA0, 0xA0, 0xA0), LV_PART_MAIN);
    lv_obj_set_clickable(g_notice_label, false);
    lv_label_set_text(g_notice_label, g_notice_text);

    ESP_LOGI(TAG, "view built: %u widgets", static_cast<unsigned>(g_widget_count));
    return ESP_OK;
}

void lvgl_set_notice(const char* text) {
    if (text == nullptr) {
        text = "";
    }
    if (std::strncmp(text, g_notice_text, sizeof(g_notice_text)) == 0) {
        return;
    }
    std::snprintf(g_notice_text, sizeof(g_notice_text), "%s", text);
    if (g_notice_label != nullptr) {
        lv_label_set_text(g_notice_label, g_notice_text);
    }
}

void lvgl_show_identify(const char* code) {
    if (g_display == nullptr) {
        return;
    }
    if (g_identify == nullptr) {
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
        lv_obj_set_style_text_font(word, &lv_font_montserrat_24, LV_PART_MAIN);
        lv_obj_set_style_text_color(word, lv_color_white(), LV_PART_MAIN);
        lv_label_set_text(word, "IDENTIFY");
        lv_obj_align(word, LV_ALIGN_CENTER, 0, -20);

        g_identify_code = lv_label_create(g_identify);
        lv_obj_set_style_text_font(g_identify_code, &lv_font_montserrat_24, LV_PART_MAIN);
        lv_obj_set_style_text_color(g_identify_code, lv_color_white(), LV_PART_MAIN);
        lv_obj_align(g_identify_code, LV_ALIGN_CENTER, 0, 20);
    }
    set_widget_text(g_identify_code, code == nullptr ? "" : code);
    lv_obj_set_hidden(g_identify, false);
    ESP_LOGI(TAG, "identify pattern shown: %s", code == nullptr ? "" : code);
}

void lvgl_hide_identify() {
    if (g_identify != nullptr) {
        lv_obj_set_hidden(g_identify, true);
        ESP_LOGI(TAG, "identify pattern hidden");
    }
}

void lvgl_apply(const RenderPlan& plan, const char* reason) {
    if (g_root == nullptr) {
        return;
    }

    // One container carries the whole burn-in offset, so a shift is one object move rather
    // than a walk over every widget.
    if (plan.shift_x != g_shown_shift_x || plan.shift_y != g_shown_shift_y) {
        g_shown_shift_x = plan.shift_x;
        g_shown_shift_y = plan.shift_y;
        lv_obj_set_pos(g_root, plan.shift_x, plan.shift_y);
    }

    const char* status_text = nullptr;
    switch (plan.screen) {
        case ScreenState::OK:
        case ScreenState::DEGRADED:
            break;
        case ScreenState::DICTIONARY_UPDATING:
            status_text = reason != nullptr ? reason : "UPDATING";
            break;
        case ScreenState::INCOMPATIBLE:
            status_text = "INCOMPATIBLE";
            break;
        case ScreenState::WAITING_FOR_VEHICLE:
            status_text = "WAITING FOR VEHICLE";
            break;
        case ScreenState::NO_SIGNAL:
            status_text = "NO DATA";
            break;
    }
    const bool status_changed =
        (status_text == nullptr) != (g_shown_status == nullptr) ||
        (status_text != nullptr && std::strcmp(status_text, g_shown_status) != 0);
    if (status_changed) {
        g_shown_status = status_text;
        if (status_text == nullptr) {
            lv_obj_set_hidden(g_status_label, true);
        } else {
            lv_label_set_text(g_status_label, status_text);
            lv_obj_set_hidden(g_status_label, false);
            lv_obj_move_foreground(g_status_label);
        }
    }

    // One status for the whole screen is said once, in the centre, not again by every widget.
    // The widgets still take every plan while hidden, so nothing stale is on them when they
    // return; returning repaints them all, since the dirty flags were spent while hidden.
    const uint8_t count = plan.widget_count < g_widget_count ? plan.widget_count : g_widget_count;
    const bool hide_widgets = status_text != nullptr;
    const bool reshow = g_widgets_hidden && !hide_widgets;
    if (hide_widgets != g_widgets_hidden) {
        g_widgets_hidden = hide_widgets;
        for (uint8_t index = 0; index < g_widget_count; index++) {
            if (g_widgets[index].container != nullptr) {
                lv_obj_set_hidden(g_widgets[index].container, hide_widgets);
            }
        }
    }
    for (uint8_t index = 0; index < count; index++) {
        const obduck::gauge_ui::WidgetRender& render = plan.widgets[index];
        if (!render.dirty && !reshow) {
            // The dirty-region discipline, in one branch. Everything else on screen is
            // already correct and is not touched.
            continue;
        }

        WidgetObjects& objects = g_widgets[index];
        apply_palette(objects, render);
        if (objects.placeholder) {
            // Not drawn until GV7: its label and NOT YET, never a value.
            set_widget_text(objects.value_label, NOT_YET_TEXT);
            continue;
        }
        set_widget_text(objects.unit_label, render.unit);

        switch (render.state) {
            case WidgetState::BLOCKED:
                // Invariant 1. Not a value, not a unit, not a hint of one.
                set_widget_text(objects.unit_label, "");
                render_no_value(objects, "UPDATING");
                break;
            case WidgetState::UNAVAILABLE:
                render_no_value(objects, "N/A");
                break;
            case WidgetState::NO_DATA:
                // Invariant 2. docs/10-display-ui.md: explicit "no data", never a frozen
                // last value.
                render_no_value(objects, "NO DATA");
                break;
            case WidgetState::VALUE: {
                char text[24];
                std::snprintf(text, sizeof(text), "%.*f", static_cast<int>(render.decimals),
                              static_cast<double>(render.value));
                set_widget_text(objects.value_label, text);
                if (objects.indicator != nullptr) {
                    set_indicator_opa(objects, LV_OPA_COVER);
                    if (objects.kind == WidgetKind::DIAL) {
                        lv_arc_set_value(objects.indicator, scale_to_indicator(objects, render.value));
                    } else {
                        lv_bar_set_value(objects.indicator,
                                         scale_to_indicator(objects, render.value), LV_ANIM_OFF);
                    }
                }
                break;
            }
        }
    }
}

bool lvgl_take_action(DisplayAction& action_out) {
    if (g_pending_action == DisplayAction::NONE) {
        return false;
    }
    action_out = g_pending_action;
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
