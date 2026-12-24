// Gauge (device C) application entry point - MVP-PLAN.md step 5: the Hub's RT, under the keys
// provisioned over USB, rendered from the provisioned dictionary.
//
// WHAT IS AND IS NOT IN THIS FILE
//
// Nothing here decides what a gauge shows. The runtime dictionary, the layout interpreter,
// freshness and the burn-in policy live in lib_firmware/components/gauge_ui; what counts on the
// radio and when a group is stale (D-084) in rt_receiver; the configuration and the join in
// gauge_link. All are host-tested. gauge_radio.cpp is the radio's device glue. This file builds
// the layout, hands each RenderPlan to the display layer, and does the one job that genuinely
// needs a board.
//
// THE DISPLAY LAYER IS COMPILED EVERY TIME AND RUNS ONLY AFTER THE OWNER SIGNS OFF.
//
// board_pins.hpp says why. On the unsigned path app_main never calls into display/, so no
// panel or touch GPIO is configured, no QSPI or I2C bus is started and LVGL is never
// initialised. The pipeline below still runs and reports its plan on the console.
//
// PROVISIONING COMES FIRST, AND IT DOES NOT TOUCH THE DISPLAY.
//
// app_main starts the Console product protocol over USB (gauge_usb.cpp) and the provisioning
// stores (lib_firmware/components/product_stack) before anything else, on the signed and the
// unsigned path alike. The active bundle is handed to gauge_radio, which copies its keys and
// parses its dictionary.
//
// THE DICTIONARY IS THE PROVISIONED ONE, AND ONLY THE HUB'S BEACON BINDS IT.
//
// Invariant 1. There is no embedded dictionary and no simulated source: an unprovisioned Gauge
// renders nothing and says it waits for provisioning, and a provisioned one renders nothing
// until the Hub's group-authenticated ProjectBeacon names the same SHA-256. The foot of the
// screen shows the provisioned dictionary's hash (gauge_radio::notice()). The layout below
// still names signals, never slots (invariant 8), and one of them (`oil_pressure_kpa`) is not in
// the placeholder dictionary, so that widget shows unavailable while the rest of the view
// works: docs/09-versioning.md's "degrade per widget, not per screen".
//
// NO VEHICLE CONSTANTS IN SHARED FIRMWARE. The ranges below are an application's demo
// configuration, supplied BY NAME. lib_firmware knows none of them.

#include "obduck/gauge_ui/burn_in.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"

#include "gauge_radio.hpp"
#include "gauge_usb.hpp"
#include "obduck/product_stack/product_stack.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "provisioning.pb.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"

#include "display/board_pins.hpp"
#include "display/gauge_lvgl.hpp"
#include "display/panel.hpp"
#include "display/touch_ft3168.hpp"

#include <cstring>

namespace {

const char* TAG = "gauge";

using namespace obduck::gauge_ui;

// 50 Hz render tick. The RT plane is 20-60 Hz (PROJECT.md), and the interpreter's dirty
// flags mean a tick that changed nothing costs no pixels.
constexpr uint32_t TICK_PERIOD_MS = 20;

// The shipping cadence is every three minutes. Step 3 needs the shift to be seen, so the
// bring-up demo runs it faster. The policy and its default stay in gauge_ui.
constexpr uint32_t BRINGUP_PIXEL_SHIFT_PERIOD_MS = 30000;

constexpr uint32_t STATUS_PERIOD_MS = 5000;
constexpr uint32_t DISPLAY_OFF_NOTICE_PERIOD_MS = 30000;

LayoutInterpreter g_interpreter;
PixelShift g_pixel_shift;
DisplayLayout g_layout;

// The sign-off, read through volatile on purpose. board::PINS_VERIFIED is a compile-time
// false until the owner signs off, so a plain `if` lets the optimiser delete the whole display
// path, and the linker then never pulls in display/ or LVGL. The build would still pass, while
// proving nothing about any of it, and the image the owner signs off would not be the image
// that was built. This changes what gets linked and nothing about what runs.
const volatile bool g_pins_signed_off = obduck_gauge::board::PINS_VERIFIED;

// True only once the owner has signed off and the panel came up. Every call into display/
// after app_main's bring-up is behind this.
bool g_display_ready = false;


constexpr uint32_t DEMO_ORANGE_RGB = 0xFF8C1Au;
constexpr uint32_t DEMO_ORANGE_DIM_RGB = 0xD97A1Fu;
constexpr uint32_t DEMO_NO_DATA_RGB = 0xFF453Au;

constexpr uint8_t DIAL_STYLE = 0;
constexpr uint8_t NUMBER_STYLE = 1;
constexpr uint8_t BAR_STYLE = 2;
constexpr uint8_t LAMP_STYLE = 3;

uint32_t now_ms() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

Widget dial(const char* signal_name, const char* unit, float minimum, float maximum,
            const char* label, int16_t x, int16_t y, uint16_t size, float epsilon) {
    Widget widget = make_widget(signal_name, WidgetKind::DIAL, minimum, maximum);
    std::memcpy(widget.expect_unit, unit, std::strlen(unit) + 1);
    std::memcpy(widget.label, label, std::strlen(label) + 1);
    widget.style_index = DIAL_STYLE;
    widget.x = x;
    widget.y = y;
    widget.width = size;
    widget.height = size;
    widget.dirty_epsilon = epsilon;
    return widget;
}

Widget number(const char* signal_name, const char* unit, float minimum, float maximum,
              const char* label, int16_t x, int16_t y, uint16_t width, uint16_t height, uint8_t decimals,
              float epsilon) {
    Widget widget = make_widget(signal_name, WidgetKind::NUMBER, minimum, maximum);
    std::memcpy(widget.expect_unit, unit, std::strlen(unit) + 1);
    std::memcpy(widget.label, label, std::strlen(label) + 1);
    widget.style_index = NUMBER_STYLE;
    widget.x = x;
    widget.y = y;
    widget.width = width;
    widget.height = height;
    widget.decimals = decimals;
    widget.dirty_epsilon = epsilon;
    return widget;
}

Widget bar(const char* signal_name, const char* unit, const char* label, int16_t x, int16_t y,
           uint16_t width, uint16_t height) {
    Widget widget = make_widget(signal_name, WidgetKind::BAR, 0.0f, 100.0f);
    std::memcpy(widget.expect_unit, unit, std::strlen(unit) + 1);
    std::memcpy(widget.label, label, std::strlen(label) + 1);
    widget.style_index = BAR_STYLE;
    widget.x = x;
    widget.y = y;
    widget.width = width;
    widget.height = height;
    widget.dirty_epsilon = 0.5f;
    return widget;
}

Widget lamp(const char* signal_name, const char* unit, const char* label, int16_t x, int16_t y,
            uint16_t width, uint16_t height) {
    Widget widget = make_widget(signal_name, WidgetKind::LAMP, 0.0f, 1.0f);
    std::memcpy(widget.expect_unit, unit, std::strlen(unit) + 1);
    std::memcpy(widget.label, label, std::strlen(label) + 1);
    widget.style_index = LAMP_STYLE;
    widget.x = x;
    widget.y = y;
    widget.width = width;
    widget.height = height;
    return widget;
}

// The bring-up view. Four widgets across three acquisition groups, plus one signal this
// dictionary does not carry.
void build_demo_layout(DisplayProfileId profile) {
    g_layout = DisplayLayout();
    g_layout.display_profile = profile;
    g_layout.follow_group = false;

    for (WidgetKind kind : {WidgetKind::DIAL, WidgetKind::NUMBER, WidgetKind::BAR,
                            WidgetKind::LAMP}) {
        GaugeStyle style;
        style.kind = kind;
        // Orange values and indicators, at the owner's request after the first look at the
        // panel (2026-12-22): navy on light grey did not read at a glance. Labels and units
        // are the same orange, a little dimmer, so they stay secondary as the burn-in list
        // asks. NO DATA is red, because orange now means a live value.
        style.colors.foreground_rgb = DEMO_ORANGE_RGB;
        style.colors.accent_rgb = DEMO_ORANGE_RGB;
        style.colors.muted_rgb = DEMO_ORANGE_DIM_RGB;
        style.colors.warning_rgb = DEMO_NO_DATA_RGB;
        g_layout.add_style(style);
    }

    View road;
    std::memcpy(road.name, "Road", sizeof("Road"));
    road.add(dial("engine_rpm", "rpm", 0.0f, 8000.0f, "ENGINE RPM", 58, 40, 350, 25.0f));
    road.add(number("coolant_c", "degC", -40.0f, 150.0f, "COOLANT", 40, 300, 160, 60, 0,
                    0.5f));
    road.add(number("vehicle_speed", "kph", 0.0f, 300.0f, "SPEED", 266, 300, 160, 60, 0,
                    0.5f));
    // Not in the embedded dictionary. Renders unavailable, and the rest of the view does not
    // care - which is the behaviour, not an oversight.
    road.add(number("oil_pressure_kpa", "kPa", 0.0f, 1000.0f, "OIL", 153, 380, 160, 50, 0,
                    1.0f));
    g_layout.add_view(road);

    View engine;
    std::memcpy(engine.name, "Engine", sizeof("Engine"));
    engine.add(dial("map_kpa", "kPa", 0.0f, 260.0f, "MANIFOLD", 58, 40, 260, 1.0f));
    engine.add(bar("throttle_pct", "pct", "THROTTLE", 80, 330, 306, 60));
    engine.add(lamp("mil_on", "bool", "MIL", 330, 80, 80, 80));
    g_layout.add_view(engine);
}

void handle_display_action() {
    obduck_gauge::display::DisplayAction action;
    if (!obduck_gauge::display::lvgl_take_action(action)) {
        return;
    }

    bool view_changed = false;
    switch (action) {
        case obduck_gauge::display::DisplayAction::NEXT_VIEW:
            view_changed = g_interpreter.next_view();
            break;
        case obduck_gauge::display::DisplayAction::PREVIOUS_VIEW:
            view_changed = g_interpreter.previous_view();
            break;
        case obduck_gauge::display::DisplayAction::OPEN_MENU:
            // The shallow brightness/view/device-info menu is a later device-view tree. The
            // policy boundary is active now: only a long press can request it; taps cannot.
            ESP_LOGI(TAG, "long press requested the device menu");
            return;
        case obduck_gauge::display::DisplayAction::NONE:
            return;
    }

    if (!view_changed) {
        return;
    }
    ESP_ERROR_CHECK_WITHOUT_ABORT(
        obduck_gauge::display::lvgl_build_view(g_interpreter.current_view()));
    ESP_LOGI(TAG, "local view %u/%u: %s", static_cast<unsigned>(g_interpreter.current_view_index() + 1),
             static_cast<unsigned>(g_interpreter.view_count()), g_interpreter.current_view().name);
    if (g_interpreter.follows_group()) {
        // The local switch never waits for ctl. Once the authenticated display-to-display
        // action exists, this is where the same index is queued for peers.
        ESP_LOGI(TAG, "follow-group notification pending ctl integration");
    }
}

// Unmissable, and repeated, because the first copy scrolls away during boot.
void log_unverified_banner() {
    ESP_LOGE(TAG, "****************************************************************");
    ESP_LOGE(TAG, "* DISPLAY OFF: the board pins have not been signed off.");
    ESP_LOGE(TAG, "* Nothing has been driven on any panel, touch or display GPIO.");
    ESP_LOGE(TAG, "* Check fw_gauge/main/display/board_pins.hpp against THIS unit:");
    ESP_LOGE(TAG, "*   board  Waveshare ESP32-S3-Touch-AMOLED-1.43");
    ESP_LOGE(TAG, "*   QSPI   CS 9, CLK 10, D0-D3 11-14, RESET 21");
    ESP_LOGE(TAG, "*   touch  I2C SDA 47, SCL 48, address 0x38");
    ESP_LOGE(TAG, "* Then uncomment #define OBDUCK_GAUGE_PINS_VERIFIED in that file");
    ESP_LOGE(TAG, "* and rebuild. fw_gauge/README.md, Bring-up, has the full procedure.");
    ESP_LOGE(TAG, "****************************************************************");
}

// The largest block lvgl_init() can take its partial buffers from, around each boot step: it
// needs two contiguous PARTIAL_BUFFER_BYTES blocks of internal DMA-capable RAM, and Wi-Fi's start
// takes internal RAM of its own.
void log_internal_dma(const char* when) {
    ESP_LOGI(TAG, "internal DMA RAM %s: largest free block %u B, free %u B (the display needs two "
                  "of %u B)",
             when,
             static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)),
             static_cast<unsigned>(obduck_gauge::board::PARTIAL_BUFFER_BYTES));
}

void log_display_failed_notice() {
    ESP_LOGE(TAG, "display did not come up: running without it. The reason is earlier in "
                  "this log, or reset the board to see it again.");
}

void report_status() {
    // Repeated, because boot messages go out before a host has the log open.
    obduck_gauge::radio::log_status();
    ESP_LOGI(TAG, "status: internal RAM free %u B (lowest %u B, largest DMA block %u B), PSRAM "
                  "free %u B, stack free %u B",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(
                 heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
             static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));

    if (!g_display_ready) {
        return;
    }

    obduck_gauge::display::DisplayStats stats;
    obduck_gauge::display::lvgl_take_stats(stats);
    const obduck_gauge::display::PanelIdentity& panel = obduck_gauge::display::panel_identity();
    ESP_LOGI(TAG, "panel: %s RDID 0x%02x 0x%02x 0x%02x%s; frames %u, average %.1f ms, worst "
                  "%.1f ms, %u px per frame, flush timeouts %u",
             obduck_gauge::display::panel_controller_name(panel.controller), panel.id1, panel.id2,
             panel.id3, panel.assumed_from_no_response ? " (assumed: ID1 read 0xFF)" : "",
             static_cast<unsigned>(stats.frames), static_cast<double>(stats.average_us) / 1000.0,
             static_cast<double>(stats.worst_us) / 1000.0,
             static_cast<unsigned>(stats.pixels_per_frame),
             static_cast<unsigned>(stats.flush_timeouts));

    const obduck_gauge::display::TouchStatus& touch = obduck_gauge::display::touch_status();
    ESP_LOGI(TAG, "touch: %s, reg A3=0x%02x A6=0x%02x A8=0x%02x, presses %u, last (%u, %u), read "
                  "errors %u",
             touch.responding ? "responding" : "NOT RESPONDING", touch.reg_a3, touch.reg_a6,
             touch.reg_a8, static_cast<unsigned>(touch.presses),
             static_cast<unsigned>(touch.last_x), static_cast<unsigned>(touch.last_y),
             static_cast<unsigned>(touch.read_errors));
}

// One pass: the radio's snapshot through the interpreter, then the display. The radio task
// fills the snapshot; evaluating takes its lock for the moment it reads, so a frame is never
// applied half-way through a plan.
void tick(uint32_t now) {
    if (g_pixel_shift.advance(now)) {
        g_interpreter.set_pixel_shift(g_pixel_shift.shift_x(), g_pixel_shift.shift_y());
        ESP_LOGI(TAG, "burn-in shift to (%d, %d)", static_cast<int>(g_pixel_shift.shift_x()),
                 static_cast<int>(g_pixel_shift.shift_y()));
    }

    RenderPlan plan;
    obduck_gauge::radio::evaluate(g_interpreter, plan);

    char notice[48];
    obduck_gauge::radio::notice(notice, sizeof(notice));
    if (g_display_ready) {
        obduck_gauge::display::lvgl_set_notice(notice);
        obduck_gauge::display::lvgl_apply(plan);
        obduck_gauge::display::lvgl_tick();
        handle_display_action();
    } else {
        // No display. Report the plan instead of drawing it, once a second, so a bring-up
        // run on a bare board still says what a screen would have shown.
        static uint32_t last_report_ms = 0;
        if (now - last_report_ms >= 1000) {
            last_report_ms = now;
            ESP_LOGI(TAG, "screen %s (%s), %u/%u widgets dirty", screen_state_name(plan.screen), notice,
                     static_cast<unsigned>(plan.dirty_count()),
                     static_cast<unsigned>(plan.widget_count));
            for (std::size_t index = 0; index < plan.widget_count; index++) {
                const WidgetRender& render = plan.widgets[index];
                const View& view = g_interpreter.current_view();
                if (render.state == WidgetState::VALUE) {
                    ESP_LOGI(TAG, "  %-24s %10.2f %-6s age %u ms",
                             view.widgets[index].signal_name, static_cast<double>(render.value),
                             render.unit, static_cast<unsigned>(render.age_ms));
                } else {
                    ESP_LOGI(TAG, "  %-24s %10s", view.widgets[index].signal_name,
                             widget_state_name(render.state));
                }
            }
        }
    }

    static uint32_t last_status_ms = 0;
    if (now - last_status_ms >= STATUS_PERIOD_MS) {
        last_status_ms = now;
        report_status();
    }

    static uint32_t last_notice_ms = 0;
    if (!g_display_ready && now - last_notice_ms >= DISPLAY_OFF_NOTICE_PERIOD_MS) {
        last_notice_ms = now;
        if (g_pins_signed_off) {
            log_display_failed_notice();
        } else {
            log_unverified_banner();
        }
    }
}

}  // namespace

// The hardware string a provisioning bundle's `hardware` field must equal. Hello reports it in
// `hardware_revision`, the one field the protocol has for it, so it must fit 24 characters.
const char* const GAUGE_HARDWARE_STRING = "waveshare-amoled-143";

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "OBDuck Gauge - the Hub's RT over the radio, from the provisioned dictionary");

    // The product stack first, so a Gauge whose display never comes up can still be
    // provisioned. Nothing in this path touches the display, and no GPIO of the panel or
    // touch controller is configured by it.
    log_internal_dma("at boot");
    obduck::product_stack::Config product;
    product.device_kind = obduck::usb_protocol::DEVICE_ROLE_GAUGE;
    product.bundle_role = obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE;
    product.hardware = GAUGE_HARDWARE_STRING;
    product.task_name = "gauge_product";
    product.output = &obduck_gauge::usb::product_output();
    product.on_configuration = &obduck_gauge::radio::on_configuration;
    if (!obduck::product_stack::start(product)) {
        ESP_LOGE(TAG, "product protocol did not start");
    }
    log_internal_dma("after the product stack");
    if (!obduck_gauge::usb::start(&obduck::product_stack::received,
                                  &obduck::product_stack::line_state)) {
        ESP_LOGE(TAG, "USB did not start; no Console product interface");
    }
    log_internal_dma("after USB");

    // The display's buffers before Wi-Fi. lvgl_init() needs two contiguous blocks of internal
    // DMA-capable RAM, and Wi-Fi's start takes internal RAM of its own, which can leave no
    // block that large. The radio does not wait for the display to work: it starts next,
    // whatever the display did.
    //
    // The sign-off. Everything in display/ is behind this branch: until the owner has signed
    // off, not one panel or touch GPIO is configured and no bus is started.
    DisplayProfileId profile = DisplayProfileId::WAVESHARE_143_SH8601;
    if (g_pins_signed_off) {
        const esp_err_t display_status = obduck_gauge::display::lvgl_init();
        if (display_status == ESP_OK) {
            g_display_ready = true;
            if (obduck_gauge::display::panel_identity().controller ==
                obduck_gauge::display::PanelController::CO5300) {
                profile = DisplayProfileId::WAVESHARE_143_CO5300;
            }
        } else {
            // Not ESP_ERROR_CHECK: a reboot loop would hide the reason, and the rest of the
            // Gauge has no need of the display to keep running.
            ESP_LOGE(TAG, "display init failed: %s", esp_err_to_name(display_status));
            log_display_failed_notice();
        }
    } else {
        log_unverified_banner();
    }
    log_internal_dma("after the display");

    // Invariant 1. A Gauge with no dictionary it can prove it understands does not fall back to
    // something plausible; it renders nothing and says why.
    obduck_gauge::radio::start();
    log_internal_dma("after the radio");

    build_demo_layout(profile);

    const LayoutValidationResult layout_status = g_interpreter.set_layout(g_layout);
    if (!layout_status.ok()) {
        ESP_LOGE(TAG, "demo layout refused: %s", layout_validation_error_name(layout_status.error));
        return;
    }
    g_pixel_shift.configure(DEFAULT_PIXEL_SHIFT_RADIUS, BRINGUP_PIXEL_SHIFT_PERIOD_MS);
    g_pixel_shift.advance(now_ms());

    ESP_LOGI(TAG, "%u widgets in the first view; they resolve once the Hub's beacon binds the "
                  "dictionary",
             static_cast<unsigned>(g_interpreter.current_view().widget_count));

    if (g_display_ready) {
        const esp_err_t view_status =
            obduck_gauge::display::lvgl_build_view(g_interpreter.current_view());
        if (view_status != ESP_OK) {
            ESP_LOGE(TAG, "building the view failed: %s", esp_err_to_name(view_status));
            g_display_ready = false;
        }
    }

    // A fixed cadence. Sleeping a whole period after each tick made the period the tick's own
    // work plus 20 ms, which capped the frame rate well below the 50 Hz this loop is for.
    TickType_t last_wake = xTaskGetTickCount();
    while (true) {
        tick(now_ms());
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(TICK_PERIOD_MS));
    }
}
