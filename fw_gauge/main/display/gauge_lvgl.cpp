// LVGL 9 rendering. DEVICE ONLY, NOT COMPILED BY DEFAULT, UNVERIFIED - see the header.

#include "display/gauge_lvgl.hpp"

#include "display/board_pins.hpp"
#include "display/panel_sh8601.hpp"
#include "display/touch_ft3168.hpp"

#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"

#include <cstddef>
#include <cstdio>

namespace obduck_gauge {
namespace display {
namespace {

const char* TAG = "gauge.lvgl";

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
//
// 466 x 40 px x 2 B = 37,280 B each, 74,560 B for the pair. A full frame would be 434 KB.
constexpr int PARTIAL_BUFFER_LINES = 40;
constexpr size_t PARTIAL_BUFFER_BYTES =
    static_cast<size_t>(board::PANEL_WIDTH_PX) * PARTIAL_BUFFER_LINES * 2u;

static_assert(PARTIAL_BUFFER_LINES * 10 <= board::PANEL_HEIGHT_PX + PARTIAL_BUFFER_LINES,
              "the buffer is meant to be about a tenth of the screen, not most of it");

lv_display_t* g_display = nullptr;
lv_indev_t* g_indev = nullptr;
uint8_t* g_buffer_a = nullptr;
uint8_t* g_buffer_b = nullptr;

// One container per view. The burn-in shift moves this, not the widgets.
lv_obj_t* g_root = nullptr;
lv_obj_t* g_status_label = nullptr;

struct WidgetObjects {
    lv_obj_t* container = nullptr;
    // DIAL, BAR and LAMP draw through this; NUMBER leaves it null.
    lv_obj_t* indicator = nullptr;
    lv_obj_t* value_label = nullptr;
    lv_obj_t* unit_label = nullptr;
    lv_obj_t* name_label = nullptr;
    WidgetKind kind = WidgetKind::NUMBER;
    float range_min = 0.0f;
    float range_max = 1.0f;
    uint8_t decimals = 0;
};

WidgetObjects g_widgets[MAX_WIDGETS_PER_VIEW];
uint8_t g_widget_count = 0;
DisplayAction g_pending_action = DisplayAction::NONE;

bool IRAM_ATTR on_color_trans_done(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*,
                                   void* user_context) {
    lv_display_flush_ready(static_cast<lv_display_t*>(user_context));
    return false;
}

void flush_callback(lv_display_t* display, const lv_area_t* area, uint8_t* pixels) {
    // LVGL 9 gives RGB565 in native byte order; the panel wants big-endian over the wire.
    lv_draw_sw_rgb565_swap(pixels, lv_area_get_size(area));
    const esp_err_t status = esp_lcd_panel_draw_bitmap(panel_handle(), area->x1, area->y1,
                                                       area->x2 + 1, area->y2 + 1, pixels);
    if (status != ESP_OK) {
        ESP_LOGE(TAG, "draw_bitmap failed: %d", static_cast<int>(status));
        lv_display_flush_ready(display);
    }
}

void touch_read_callback(lv_indev_t*, lv_indev_data_t* data) {
    esp_lcd_touch_handle_t touch = touch_handle();
    if (touch == nullptr) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    uint16_t x = 0;
    uint16_t y = 0;
    uint16_t strength = 0;
    uint8_t point_count = 0;

    esp_lcd_touch_read_data(touch);
    const bool pressed = esp_lcd_touch_get_coordinates(touch, &x, &y, &strength, &point_count, 1);
    if (pressed && point_count > 0) {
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
    if (label != nullptr) {
        lv_label_set_text(label, text);
    }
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
        lv_obj_set_style_opa(objects.indicator, LV_OPA_30, LV_PART_INDICATOR);
    }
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

void apply_palette(WidgetObjects& objects, const obduck::gauge_ui::WidgetRender& render) {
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
    if (objects.kind == WidgetKind::DIAL) {
        lv_obj_set_style_arc_color(objects.indicator, rgb_color(colors.muted_rgb), LV_PART_MAIN);
        lv_obj_set_style_arc_color(objects.indicator, state_color, LV_PART_INDICATOR);
    } else {
        lv_obj_set_style_bg_color(objects.indicator, rgb_color(colors.muted_rgb), LV_PART_MAIN);
        lv_obj_set_style_bg_color(objects.indicator, state_color, LV_PART_INDICATOR);
    }
}

}  // namespace

esp_err_t lvgl_init() {
    if (g_display != nullptr) {
        return ESP_ERR_INVALID_STATE;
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
    lv_display_set_buffers(g_display, g_buffer_a, g_buffer_b, PARTIAL_BUFFER_BYTES,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);

    // The panel is brought up AFTER lv_display_create because the transfer-done callback
    // has to carry the display handle, and it is brought up BEFORE the first flush because
    // flush_callback() writes through panel_handle(). That ordering is the reason panel and
    // touch init live in here rather than in app_main.
    const esp_err_t panel_status = panel_init(on_color_trans_done, g_display);
    if (panel_status != ESP_OK) {
        return panel_status;
    }
    const esp_err_t touch_status = touch_init();
    if (touch_status != ESP_OK) {
        return touch_status;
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

    // True black background. Free on OLED, and it costs no power (docs/10-display-ui.md's
    // burn-in list).
    lv_obj_set_style_bg_color(screen, lv_color_black(), LV_PART_MAIN);

    g_root = lv_obj_create(screen);
    lv_obj_remove_style_all(g_root);
    lv_obj_set_size(g_root, board::PANEL_WIDTH_PX, board::PANEL_HEIGHT_PX);
    lv_obj_set_pos(g_root, 0, 0);
    lv_obj_add_event_cb(g_root, on_gesture, LV_EVENT_GESTURE, nullptr);
    lv_obj_add_event_cb(g_root, on_long_press, LV_EVENT_LONG_PRESSED, nullptr);

    for (uint8_t index = 0; index < view.widget_count; index++) {
        const obduck::gauge_ui::Widget& widget = view.widgets[index];
        WidgetObjects& objects = g_widgets[index];
        objects.kind = widget.kind;
        objects.range_min = widget.range_min;
        objects.range_max = widget.range_max;
        objects.decimals = widget.decimals;

        objects.container = lv_obj_create(g_root);
        lv_obj_remove_style_all(objects.container);
        lv_obj_set_pos(objects.container, widget.x, widget.y);
        lv_obj_set_size(objects.container, widget.width, widget.height);

        switch (widget.kind) {
            case WidgetKind::DIAL:
                objects.indicator = lv_arc_create(objects.container);
                lv_obj_set_size(objects.indicator, widget.width, widget.height);
                lv_arc_set_range(objects.indicator, 0, 1000);
                lv_arc_set_bg_angles(objects.indicator, 135, 45);
                lv_obj_remove_flag(objects.indicator, LV_OBJ_FLAG_CLICKABLE);
                break;
            case WidgetKind::BAR:
                objects.indicator = lv_bar_create(objects.container);
                lv_obj_set_size(objects.indicator, widget.width, widget.height / 4);
                lv_bar_set_range(objects.indicator, 0, 1000);
                break;
            case WidgetKind::LAMP:
                objects.indicator = lv_bar_create(objects.container);
                lv_obj_set_size(objects.indicator, widget.height / 2, widget.height / 2);
                // Same 0..1000 indicator range as the others, so scale_to_indicator() is
                // the only place that knows how a value becomes a position.
                lv_bar_set_range(objects.indicator, 0, 1000);
                break;
            case WidgetKind::NUMBER:
                break;
        }

        objects.value_label = lv_label_create(objects.container);
        lv_obj_center(objects.value_label);
        lv_label_set_text(objects.value_label, "--");

        objects.unit_label = lv_label_create(objects.container);
        lv_obj_align(objects.unit_label, LV_ALIGN_BOTTOM_MID, 0, 0);
        // Dimmed static chrome, from the same burn-in list.
        lv_obj_set_style_opa(objects.unit_label, LV_OPA_60, LV_PART_MAIN);
        lv_label_set_text(objects.unit_label, "");

        objects.name_label = lv_label_create(objects.container);
        lv_obj_align(objects.name_label, LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_opa(objects.name_label, LV_OPA_60, LV_PART_MAIN);
        lv_label_set_text(objects.name_label, widget.label);

        g_widget_count++;
    }

    g_status_label = lv_label_create(g_root);
    lv_obj_center(g_status_label);
    lv_obj_set_style_text_color(g_status_label, lv_color_white(), LV_PART_MAIN);
    lv_obj_remove_flag(g_status_label, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(g_status_label, LV_OBJ_FLAG_HIDDEN);

    ESP_LOGI(TAG, "view built: %u widgets", static_cast<unsigned>(g_widget_count));
    return ESP_OK;
}

void lvgl_apply(const RenderPlan& plan) {
    if (g_root == nullptr) {
        return;
    }

    // One container carries the whole burn-in offset, so a shift is one object move rather
    // than a walk over every widget.
    lv_obj_set_pos(g_root, plan.shift_x, plan.shift_y);

    const char* status_text = nullptr;
    switch (plan.screen) {
        case ScreenState::OK:
        case ScreenState::DEGRADED:
            break;
        case ScreenState::DICTIONARY_UPDATING:
            status_text = "UPDATING";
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
    if (status_text == nullptr) {
        lv_obj_add_flag(g_status_label, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(g_status_label, status_text);
        lv_obj_remove_flag(g_status_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_status_label);
    }

    const uint8_t count = plan.widget_count < g_widget_count ? plan.widget_count : g_widget_count;
    for (uint8_t index = 0; index < count; index++) {
        const obduck::gauge_ui::WidgetRender& render = plan.widgets[index];
        if (!render.dirty) {
            // The dirty-region discipline, in one branch. Everything else on screen is
            // already correct and is not touched.
            continue;
        }

        WidgetObjects& objects = g_widgets[index];
        apply_palette(objects, render);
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
                    lv_obj_set_style_opa(objects.indicator, LV_OPA_COVER, LV_PART_INDICATOR);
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

uint32_t lvgl_tick() {
    return lv_timer_handler();
}

}  // namespace display
}  // namespace obduck_gauge
