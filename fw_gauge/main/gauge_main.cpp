// Gauge (device C) application entry point - MVP-PLAN.md step 5: the Hub's RT, under the keys
// provisioned over USB, rendered from the provisioned dictionary.
//
// WHAT IS AND IS NOT IN THIS FILE
//
// Nothing here decides what a gauge shows. The runtime dictionary, the layout interpreter,
// freshness and the burn-in policy live in lib_firmware/components/gauge_ui; what counts on the
// radio and when a group is stale (D-084) in rt_receiver; the configuration and the join in
// gauge_link. All are host-tested. gauge_radio.cpp is the radio's device glue. This file picks
// the layout, hands each RenderPlan to the display layer, and does the one job that genuinely
// needs a board.
//
// THE LAYOUT IS THE INSTALLED ONE, OR THE BUILT-IN ONE WITH A NOTICE (D-094).
//
// product_stack chooses at boot, from the display slots, a layout installed over USB
// (lib_firmware/components/product_stack/gauge_display.hpp) and hands it over through
// on_display. With none acceptable, a provisioned Gauge shows the built-in layout below and says
// so at the foot of the screen (Q8). A FACTORY or FAULTED Gauge shows the built-in layout with
// its waiting notice, as before. A commit of a new layout restarts the Gauge; the next boot
// chooses it. IdentifyGauge's pattern covers the screen while product_stack says it should.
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

#include "obduck/gauge_render/fonts.hpp"
#include "obduck/gauge_render/settings.hpp"
#include "obduck/gauge_ui/burn_in.hpp"
#include "obduck/gauge_ui/identify.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck/gauge_ui/settings.hpp"

#include "gauge_radio.hpp"
#include "gauge_usb.hpp"
#include "obduck/product_stack/product_stack.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/usb_protocol/object_service.hpp"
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

#include <cstdio>
#include <cstring>
#include <new>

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
// The status line warns when the main task's stack headroom falls below this (sdkconfig.defaults).
constexpr uint32_t MAIN_STACK_WARN_BYTES = 2048;
// And when LVGL's pool has ever been fuller than this, in percent: CONFIG_LV_MEM_SIZE, and under
// the TrueType value fonts the PSRAM added to it (OBDUCK_GAUGE_LVGL_PSRAM_KB), which holds the
// fonts' caches. LVGL reports its pools together.
constexpr uint32_t LVGL_POOL_WARN_PERCENT = 75;
constexpr uint32_t DISPLAY_OFF_NOTICE_PERIOD_MS = 30000;

// In PSRAM, made first thing in app_main: it holds a copy of the active format 2 layout, about
// 28 KB in all, and internal RAM is spoken for (rollout/HANDOVER.md).
LayoutInterpreter* g_interpreter = nullptr;
PixelShift g_pixel_shift;

// What product_stack chose at boot (D-094): the installed layout, or null. It lives in PSRAM for
// the program; the interpreter keeps its own copy. g_built_in_notice is Q8's: a provisioned
// Gauge with no acceptable installed layout says it shows the built-in one.
const DisplayLayout* g_installed_layout = nullptr;
bool g_built_in_notice = false;

// IdentifyGauge's code (docs/17): the stable ID's first 8 hex digits, or the factory MAC's last
// 6 on a Gauge with none. Set once at boot, from what Hello reports.
char g_identify_code[IDENTIFY_CODE_CHARS + 1] = {};
bool g_identify_shown = false;

// Settings mode (D-104): its rules are gauge_ui's, its pages gauge_render's. This file routes the
// touches to it, resets the peaks it asks for, and hands the renderer the page it shows, with
// Device info's lines. Nothing in it leaves the Gauge (invariant 12).
SettingsMode g_settings;
// The firmware's version string, as Hello reports it, copied at boot.
char g_info_firmware[obduck::gauge_render::SETTINGS_LINE_CHARS + 1] = {};
char g_info_dictionary[obduck::gauge_render::SETTINGS_LINE_CHARS + 1] = {};
char g_info_brightness[obduck::gauge_render::SETTINGS_LINE_CHARS + 1] = {};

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
constexpr uint32_t DEMO_TRACK_RGB = 0x41250Au;

constexpr uint8_t DIAL_STYLE = 0;
constexpr uint8_t NUMBER_STYLE = 1;
constexpr uint8_t BAR_STYLE = 2;
constexpr uint8_t LAMP_STYLE = 3;

uint32_t now_ms() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

// One channel converting from the dictionary's own unit (gain 1, offset 0) and showing it in
// `unit`. The built-in layout converts nothing: a conversion is the Console's to write.
Channel channel(const char* signal_name, const char* source_unit, DisplayUnit unit,
                const char* label, float minimum, float maximum, uint8_t decimals,
                float epsilon) {
    OneChannelWidget entry =
        make_widget(signal_name, source_unit, WidgetKind::NUMBER, minimum, maximum);
    Channel& result = entry.channel;
    std::memcpy(result.label, label, std::strlen(label) + 1);
    result.unit = unit;
    result.decimals = decimals;
    result.dirty_epsilon = epsilon;
    return result;
}

Widget placed(WidgetKind kind, uint8_t style_index, int16_t x, int16_t y, uint16_t width,
              uint16_t height) {
    Widget widget;
    widget.kind = kind;
    widget.style_index = style_index;
    widget.x = x;
    widget.y = y;
    widget.width = width;
    widget.height = height;
    widget.flags = WIDGET_FLAG_SHOW_VALUE | WIDGET_FLAG_SHOW_LABEL;
    return widget;
}

void add(View& view, const Widget& widget, const Channel& source) {
    if (!view.add(widget, &source, 1)) {
        ESP_LOGE(TAG, "the built-in layout does not fit its view");
    }
}

// The built-in layout (D-094 Q8): the bring-up view. Four widgets across three acquisition
// groups, plus one signal this dictionary does not carry. Built into `layout`, which the
// caller has value-initialised (in PSRAM: a format 2 DisplayLayout is about 25 KB).
void build_demo_layout(DisplayLayout& layout, DisplayProfileId profile) {
    layout.display_profile = profile;
    layout.follow_group = false;

    for (uint8_t index = 0; index <= LAMP_STYLE; index++) {
        GaugeStyle style;
        style.style = StyleId::ROUNDED_RING;
        style.value_font = ValueFont::NUNITO_800;
        // Orange values and indicators, at the owner's request after the first look at the
        // panel (2026-12-22): navy on light grey did not read at a glance. Labels and units
        // are the same orange, a little dimmer, so they stay secondary as the burn-in list
        // asks. NO DATA is red, because orange now means a live value. The track is the dim
        // orange mixed toward black, as the dial drew it before styles carried a track.
        style.colors.background_rgb = 0x000000u;
        style.colors.foreground_rgb = DEMO_ORANGE_RGB;
        style.colors.accent_rgb = DEMO_ORANGE_RGB;
        style.colors.muted_rgb = DEMO_ORANGE_DIM_RGB;
        style.colors.warning_rgb = DEMO_NO_DATA_RGB;
        style.colors.track_rgb = DEMO_TRACK_RGB;
        style.colors.accent2_rgb = DEMO_ORANGE_DIM_RGB;
        layout.add_style(style);
    }

    View road;
    std::memcpy(road.name, "Road", sizeof("Road"));
    add(road, placed(WidgetKind::DIAL, DIAL_STYLE, 58, 40, 350, 350),
        channel("engine_rpm", "rpm", DisplayUnit::RPM, "ENGINE RPM", 0.0f, 8000.0f, 0, 25.0f));
    add(road, placed(WidgetKind::NUMBER, NUMBER_STYLE, 40, 300, 160, 60),
        channel("coolant_c", "degC", DisplayUnit::DEGC, "COOLANT", -40.0f, 150.0f, 0, 0.5f));
    add(road, placed(WidgetKind::NUMBER, NUMBER_STYLE, 266, 300, 160, 60),
        channel("vehicle_speed", "kph", DisplayUnit::KPH, "SPEED", 0.0f, 300.0f, 0, 0.5f));
    // Not in the embedded dictionary. Renders unavailable, and the rest of the view does not
    // care - which is the behaviour, not an oversight.
    add(road, placed(WidgetKind::NUMBER, NUMBER_STYLE, 153, 380, 160, 50),
        channel("oil_pressure_kpa", "kPa", DisplayUnit::KPA, "OIL", 0.0f, 1000.0f, 0, 1.0f));
    layout.add_view(road);

    View engine;
    std::memcpy(engine.name, "Engine", sizeof("Engine"));
    add(engine, placed(WidgetKind::DIAL, DIAL_STYLE, 58, 40, 260, 260),
        channel("map_kpa", "kPa", DisplayUnit::KPA, "MANIFOLD", 0.0f, 260.0f, 0, 1.0f));
    add(engine, placed(WidgetKind::BAR, BAR_STYLE, 80, 330, 306, 60),
        channel("throttle_pct", "pct", DisplayUnit::PCT, "THROTTLE", 0.0f, 100.0f, 0, 0.5f));
    OneChannelWidget mil = make_widget("mil_on", "bool", WidgetKind::LAMP, 0.0f, 0.0f);
    std::memcpy(mil.channel.label, "MIL", sizeof("MIL"));
    add(engine, placed(WidgetKind::LAMP, LAMP_STYLE, 330, 80, 80, 80), mil.channel);
    layout.add_view(engine);
}

// product_stack's boot handlers, inside start() and before the product task exists.
void on_configuration(const obduck::product_stack::BootConfiguration& configuration,
                      void* context) {
    obduck_gauge::radio::on_configuration(configuration, context);
    const obduck::usb_protocol::DeviceState& state = *configuration.state;
    identify_code(state.device_id.empty() ? nullptr : state.device_id.data(),
                  state.device_id.length(),
                  state.factory_wifi_mac.empty() ? nullptr : state.factory_wifi_mac.data(),
                  state.factory_wifi_mac.length(), g_identify_code, sizeof(g_identify_code));
    std::snprintf(g_info_firmware, sizeof(g_info_firmware), "%.*s", static_cast<int>(state.firmware_version.length()),
                  state.firmware_version.data());
}

void on_display(const obduck::product_stack::BootDisplay& display, void* context) {
    (void)context;
    g_installed_layout = display.layout;
    g_built_in_notice = display.layout == nullptr && display.built_in_layout;
}

// The built-in layout, in PSRAM. Null only when there is no memory for it at all.
DisplayLayout* make_built_in_layout(DisplayProfileId profile) {
    void* memory = heap_caps_malloc(sizeof(DisplayLayout), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (memory == nullptr) {
        memory = heap_caps_malloc(sizeof(DisplayLayout), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (memory == nullptr) {
        return nullptr;
    }
    auto* layout = new (memory) DisplayLayout();
    build_demo_layout(*layout, profile);
    return layout;
}

// The panel as display bundles name it (schema/display.proto): what a bundle must target, and
// what opens the object family and IdentifyGauge.
uint32_t wire_profile(DisplayProfileId profile) {
    return profile == DisplayProfileId::WAVESHARE_143_CO5300
               ? obduck::usb_protocol::DISPLAY_PROFILE_WAVESHARE_143_CO5300
               : obduck::usb_protocol::DISPLAY_PROFILE_WAVESHARE_143_SH8601;
}

// IdentifyGauge's pattern over the screen while product_stack says so. Only on a running
// display: without one, IdentifyGauge was refused DISPLAY_UNAVAILABLE.
void update_identify() {
    const bool showing = obduck::product_stack::identify_showing();
    if (showing == g_identify_shown) {
        return;
    }
    g_identify_shown = showing;
    if (showing) {
        obduck_gauge::display::lvgl_show_identify(g_identify_code);
    } else {
        obduck_gauge::display::lvgl_hide_identify();
    }
}

// The current view's object tree, each widget in its own style record.
esp_err_t build_current_view() {
    const obduck::gauge_ui::GaugeStyle* styles[obduck::gauge_ui::MAX_WIDGETS_PER_VIEW] = {};
    for (uint8_t index = 0; index < obduck::gauge_ui::MAX_WIDGETS_PER_VIEW; index++) {
        styles[index] = g_interpreter->style_for_widget(index);
    }
    return obduck_gauge::display::lvgl_build_view(g_interpreter->current_view(), styles);
}

const char* settings_page_name(SettingsPage page) {
    switch (page) {
        case SettingsPage::RESET_PEAKS: return "reset peaks";
        case SettingsPage::DEVICE_INFO: return "device info";
        case SettingsPage::EXIT: return "exit";
    }
    return "?";
}

// The page settings mode shows at `now`, with Device info's lines, or null when it is closed.
// Device info shows what the Gauge already knows: the code IdentifyGauge shows (the stable ID's
// first digits, the Console's name for this Gauge), the firmware's version string, the provisioned
// dictionary's hash as the foot of the screen shortens it, and the brightness level in percent of
// the panel's maximum, the layout's or the built-in one (D-101).
const obduck::gauge_render::SettingsScreen* settings_screen(uint32_t now) {
    static obduck::gauge_render::SettingsScreen screen;
    if (!g_settings.open()) {
        return nullptr;
    }
    screen.page = g_settings.page();
    screen.peaks_reset = g_settings.peaks_reset_shown(now);
    if (screen.page == SettingsPage::DEVICE_INFO) {
        obduck_gauge::radio::dictionary_id(g_info_dictionary, sizeof(g_info_dictionary));
        const uint8_t percent = g_interpreter->brightness_percent();
        const uint8_t level = brightness_level(percent, obduck_gauge::board::DEFAULT_BRIGHTNESS);
        const unsigned shown = (static_cast<unsigned>(level) * 100u + 127u) / 255u;
        std::snprintf(g_info_brightness, sizeof(g_info_brightness), "%u%%%s", shown,
                      percent == BRIGHTNESS_PERCENT_UNSET ? " (BUILT-IN)" : "");
        screen.name = g_identify_code;
        screen.firmware = g_info_firmware;
        screen.dictionary = g_info_dictionary;
        screen.brightness = g_info_brightness;
    }
    return &screen;
}

TouchInput touch_input(obduck_gauge::display::DisplayAction action, int32_t x, int32_t y) {
    switch (action) {
        case obduck_gauge::display::DisplayAction::SWIPE_LEFT: return TouchInput::SWIPE_LEFT;
        case obduck_gauge::display::DisplayAction::SWIPE_RIGHT: return TouchInput::SWIPE_RIGHT;
        case obduck_gauge::display::DisplayAction::SWIPE_UP: return TouchInput::SWIPE_UP;
        case obduck_gauge::display::DisplayAction::SWIPE_DOWN: return TouchInput::SWIPE_DOWN;
        case obduck_gauge::display::DisplayAction::LONG_PRESS: return TouchInput::LONG_PRESS;
        case obduck_gauge::display::DisplayAction::TAP:
        case obduck_gauge::display::DisplayAction::NONE:
            break;
    }
    // The page is drawn moved by the burn-in shift; the button is judged where it is drawn.
    const bool on_button =
        g_settings.open() && obduck::gauge_render::settings_button_hit(g_settings.page(), x - g_pixel_shift.shift_x(),
                                                                       y - g_pixel_shift.shift_y());
    return on_button ? TouchInput::TAP_ON_BUTTON : TouchInput::TAP_ELSEWHERE;
}

void handle_display_action(uint32_t now) {
    obduck_gauge::display::DisplayAction action;
    int32_t x = 0;
    int32_t y = 0;
    if (!obduck_gauge::display::lvgl_take_action(action, x, y)) {
        return;
    }
    // IdentifyGauge's pattern covers the screen and takes no input (D-094): a touch while it shows
    // would open settings mode or change the view unseen beneath it.
    if (g_identify_shown) {
        return;
    }

    bool view_changed = false;
    switch (g_settings.input(touch_input(action, x, y), now)) {
        case SettingsEffect::NEXT_VIEW:
            view_changed = g_interpreter->next_view();
            break;
        case SettingsEffect::PREVIOUS_VIEW:
            view_changed = g_interpreter->previous_view();
            break;
        case SettingsEffect::RESET_PEAKS:
            // Local (D-100): every peak and gforce envelope, in every view. Nothing is sent.
            g_interpreter->reset_peaks();
            ESP_LOGI(TAG, "settings: peaks reset");
            return;
        case SettingsEffect::OPENED:
        case SettingsEffect::PAGE_CHANGED:
            ESP_LOGI(TAG, "settings: %s", settings_page_name(g_settings.page()));
            return;
        case SettingsEffect::CLOSED:
            ESP_LOGI(TAG, "settings closed");
            return;
        case SettingsEffect::NONE:
            return;
    }

    if (!view_changed) {
        return;
    }
    ESP_ERROR_CHECK_WITHOUT_ABORT(build_current_view());
    ESP_LOGI(TAG, "local view %u/%u: %s", static_cast<unsigned>(g_interpreter->current_view_index() + 1),
             static_cast<unsigned>(g_interpreter->view_count()), g_interpreter->current_view().name);
    if (g_interpreter->follows_group()) {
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
    // The main stack was cut to 10 KB on its measured peak; say so if a change eats the margin.
    if (uxTaskGetStackHighWaterMark(nullptr) < MAIN_STACK_WARN_BYTES) {
        ESP_LOGW(TAG, "main task stack: under %u B left; raise CONFIG_ESP_MAIN_TASK_STACK_SIZE",
                 static_cast<unsigned>(MAIN_STACK_WARN_BYTES));
    }
    obduck_gauge::display::PoolUsage pool;
    if (g_display_ready && obduck_gauge::display::lvgl_pool_usage(pool)) {
        ESP_LOGI(TAG, "lvgl pool: %u of %u B in use, peak %u B; %u TrueType value fonts made",
                 static_cast<unsigned>(pool.used), static_cast<unsigned>(pool.total), static_cast<unsigned>(pool.peak),
                 static_cast<unsigned>(obduck::gauge_render::value_fonts_made()));
        if (pool.total != 0 && pool.peak * 100u > pool.total * LVGL_POOL_WARN_PERCENT) {
            ESP_LOGW(TAG, "lvgl pool: peak above %u%% of %u B; raise CONFIG_LV_MEM_SIZE or "
                          "CONFIG_OBDUCK_GAUGE_LVGL_PSRAM_KB",
                     static_cast<unsigned>(LVGL_POOL_WARN_PERCENT), static_cast<unsigned>(pool.total));
        }
    }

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
        g_interpreter->set_pixel_shift(g_pixel_shift.shift_x(), g_pixel_shift.shift_y());
        ESP_LOGI(TAG, "burn-in shift to (%d, %d)", static_cast<int>(g_pixel_shift.shift_x()),
                 static_cast<int>(g_pixel_shift.shift_y()));
    }

    RenderPlan plan;
    obduck_gauge::radio::evaluate(*g_interpreter, plan);

    // The radio's line, shown under a system screen; and Q8's notice, drawn as the style's
    // BUILT-IN overlay when the built-in layout stands in for an installed one.
    char notice[64];
    obduck_gauge::radio::notice(notice, sizeof(notice));
    if (g_display_ready) {
        obduck_gauge::display::lvgl_set_notice(notice);
        obduck_gauge::display::lvgl_set_built_in(g_built_in_notice);
        // Settings mode covers the gauges, so it never stays open on its own past its timeout.
        // The plan is applied under it all the same: leaving shows the view as it is now.
        if (g_settings.advance(now)) {
            ESP_LOGI(TAG, "settings closed: %u s without a touch", static_cast<unsigned>(SETTINGS_TIMEOUT_MS / 1000u));
        }
        obduck_gauge::display::lvgl_apply(plan, obduck_gauge::radio::screen_reason(), settings_screen(now));
        update_identify();
        obduck_gauge::display::lvgl_tick();
        handle_display_action(now);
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
                // Each widget's channel 0, as the widget's own fields are.
                const Channel* channel =
                    g_interpreter->current_view().channel(static_cast<uint8_t>(index), 0);
                const char* name = channel == nullptr ? "" : channel->signal_name;
                if (render.state == WidgetState::VALUE) {
                    ESP_LOGI(TAG, "  %-24s %10.2f %-6s age %u ms", name,
                             static_cast<double>(render.value), render.unit,
                             static_cast<unsigned>(render.age_ms));
                } else {
                    ESP_LOGI(TAG, "  %-24s %10s", name, widget_state_name(render.state));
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
// `hardware_revision`, the one field the protocol has for it, so it must fit 32 characters
// (D-093). A display bundle names it too, as its target_hardware (D-094).
const char* const GAUGE_HARDWARE_STRING = "waveshare-amoled-143";

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "OBDuck Gauge - the Hub's RT over the radio, from the provisioned dictionary");
    void* interpreter_memory =
        heap_caps_malloc(sizeof(LayoutInterpreter), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (interpreter_memory == nullptr) {
        interpreter_memory =
            heap_caps_malloc(sizeof(LayoutInterpreter), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (interpreter_memory == nullptr) {
        ESP_LOGE(TAG, "no memory for the layout interpreter");
        return;
    }
    g_interpreter = new (interpreter_memory) LayoutInterpreter();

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
    product.on_configuration = &on_configuration;
    // The display slots, the boot's choice of layout, and the object family and IdentifyGauge
    // on the product port (D-094). The choice arrives in on_display, inside start().
    product.display_bundles = true;
    product.on_display = &on_display;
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
            // The panel identified: a display bundle may now target it, and IdentifyGauge has
            // somewhere to draw. Until this, both are refused DISPLAY_UNAVAILABLE.
            obduck::product_stack::set_display_profile(wire_profile(profile));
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

    // The installed layout product_stack chose, which passed every rule of the format at its
    // commit and again at this boot; otherwise the built-in one (D-094 Q8).
    bool layout_set = false;
    if (g_installed_layout != nullptr) {
        const LayoutValidationResult installed_status = g_interpreter->set_layout(*g_installed_layout);
        layout_set = installed_status.ok();
        if (layout_set) {
            ESP_LOGI(TAG, "showing the installed layout: %u views",
                     static_cast<unsigned>(g_installed_layout->view_count));
        } else {
            ESP_LOGE(TAG, "installed layout refused by the interpreter: %s; showing the built-in "
                          "layout",
                     layout_validation_error_name(installed_status.error));
            g_built_in_notice = true;
        }
    }
    if (!layout_set) {
        DisplayLayout* built_in = make_built_in_layout(profile);
        if (built_in == nullptr) {
            ESP_LOGE(TAG, "no memory for the built-in layout");
            return;
        }
        const LayoutValidationResult layout_status = g_interpreter->set_layout(*built_in);
        if (!layout_status.ok()) {
            ESP_LOGE(TAG, "built-in layout refused: %s",
                     layout_validation_error_name(layout_status.error));
            return;
        }
    }
    g_pixel_shift.configure(DEFAULT_PIXEL_SHIFT_RADIUS, BRINGUP_PIXEL_SHIFT_PERIOD_MS);
    g_pixel_shift.advance(now_ms());

    ESP_LOGI(TAG, "%u widgets in the first view; they resolve once the Hub's beacon binds the "
                  "dictionary",
             static_cast<unsigned>(g_interpreter->current_view().widget_count));

    if (g_display_ready) {
        // D-101: the installed layout's level, or the built-in one when it leaves it unset and
        // for the built-in layout. A commit restarts the Gauge, so this is every activation.
        // The view build sends it.
        obduck_gauge::display::lvgl_set_brightness_level(obduck::gauge_ui::brightness_level(
            g_interpreter->brightness_percent(), obduck_gauge::board::DEFAULT_BRIGHTNESS));
        const esp_err_t view_status = build_current_view();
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
