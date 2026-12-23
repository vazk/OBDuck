// Gauge (device C) application entry point - MVP-PLAN.md step 3, bring-up with simulated
// values.
//
// WHAT IS AND IS NOT IN THIS FILE
//
// Nothing here decides what a gauge shows. The runtime dictionary, the layout interpreter,
// freshness, the burn-in policy and the simulated source all live in
// lib_firmware/components/gauge_ui and are covered by its host tests. This file wires them
// together, hands the resulting RenderPlan to the display layer, and does the one job that
// genuinely needs a board.
//
// THE DISPLAY LAYER IS COMPILED EVERY TIME AND RUNS ONLY AFTER THE OWNER SIGNS OFF.
//
// board_pins.hpp says why. On the unsigned path app_main never calls into display/, so no
// panel or touch GPIO is configured, no QSPI or I2C bus is started and LVGL is never
// initialised. The pipeline below still runs and reports its plan on the console.
//
// PROVISIONING IS HERE, AND IT DOES NOT TOUCH THE DISPLAY.
//
// app_main starts the Console product protocol over USB (gauge_usb.cpp) and the provisioning
// stores (lib_firmware/components/product_stack) before anything else, and on the signed and
// the unsigned path alike. The bundle it persists is not what the renderer below reads: this
// pass makes a Gauge provisionable. Rendering from the provisioned dictionary is step 5, and
// this file's demo pipeline stays on the embedded one until then.
//
// THE DICTIONARY IS LOADED AT RUNTIME, NOT COMPILED IN.
//
// The canonical text of schema/generated/sigdict_canonical_v1.txt is EMBEDDED as bytes and
// PARSED at boot. It is not #included as C structs. That is not a stylistic choice: invariant
// 8 and docs/09-versioning.md require a Gauge to render a signal that did not exist when its
// firmware was built, and it can only do that if the dictionary is data it reads rather than
// code it was compiled from. In step 5 the same bytes arrive over `ctl` instead, and the only
// line that changes is where the pointer comes from.
//
// The demo view below deliberately names one signal the embedded dictionary does NOT carry
// (`oil_pressure_kpa`). On a board that widget shows unavailable while the rest of the screen
// keeps working, which is docs/09-versioning.md's "degrade per widget, not per screen" in
// front of you. The positive half of the same proof - the same layout rendering that signal
// once a dictionary carrying it arrives - is
// gauge_layout_test.a_layout_renders_a_signal_that_did_not_exist_when_the_firmware_was_built,
// because that half has to be testable without a board.
//
// NO VEHICLE CONSTANTS IN SHARED FIRMWARE. The ranges below are an application's demo
// configuration, supplied BY NAME through the dictionary. lib_firmware knows none of them.

#include "obduck/gauge_ui/burn_in.hpp"
#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck/gauge_ui/rt_adapter.hpp"
#include "obduck/gauge_ui/sim_source.hpp"
#include "obduck/gauge_ui/snapshot.hpp"
#include "obduck/wire/rt.hpp"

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

// The dictionary, embedded by EMBED_TXTFILES in CMakeLists.txt. These symbols are the
// canonical TEXT, which is also the artifact its SHA-256 identity is taken over - "the bytes
// stored are the bytes hashed" (docs/14-wire-format.md), so parsing and verifying it here
// needs nothing else.
extern "C" const uint8_t SIGDICT_CANONICAL_START[] asm("_binary_sigdict_canonical_v1_txt_start");
extern "C" const uint8_t SIGDICT_CANONICAL_END[] asm("_binary_sigdict_canonical_v1_txt_end");

constexpr uint8_t DEMO_DICT_ID = 1;
constexpr uint8_t DEMO_TOPIC_ID = 1;

// 50 Hz render tick. The RT plane is 20-60 Hz (PROJECT.md), and the interpreter's dirty
// flags mean a tick that changed nothing costs no pixels.
constexpr uint32_t TICK_PERIOD_MS = 20;

// Step 3's exit needs one acquisition group held stale while the others keep publishing, on
// the panel, and repeating so it can be watched without a button. coolant_c's group is held
// for the last 10 s of every 30 s; its max_age_ms is 2000, so its widget shows NO DATA for
// about 8 s of each cycle while RPM and speed keep moving. Named by signal, through the
// dictionary, for the same reason everything else is.
const char* const STALE_HOLD_SIGNAL = "coolant_c";
constexpr uint32_t STALE_HOLD_PERIOD_MS = 30000;
constexpr uint32_t STALE_HOLD_DURATION_MS = 10000;

// The shipping cadence is every three minutes. Step 3 needs the shift to be seen, so the
// bring-up demo runs it faster. The policy and its default stay in gauge_ui.
constexpr uint32_t BRINGUP_PIXEL_SHIFT_PERIOD_MS = 30000;

constexpr uint32_t STATUS_PERIOD_MS = 5000;
constexpr uint32_t DISPLAY_OFF_NOTICE_PERIOD_MS = 30000;

SignalDictionary g_dictionary;
SignalSnapshot g_snapshot;
SimulatedSource g_source;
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

// What became of the embedded dictionary, repeated in every status line. Boot messages go out
// before a host has the log open, so a refusal reported only once is easily never seen.
const char* g_dictionary_status = "not loaded";
uint8_t g_stale_hold_group = GROUP_INVALID;
bool g_stale_hold_engaged = false;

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

// Demo waveforms, configured BY NAME. A signal the dictionary does not carry simply cannot
// be configured, which is why these calls are checked rather than fired and forgotten.
void configure_demo_waveforms() {
    SimSlotConfig rpm;
    rpm.min = 750.0f;
    rpm.max = 6800.0f;
    rpm.period_ms = 7000;
    rpm.waveform = Waveform::SINE;
    if (!g_source.configure_signal("engine_rpm", rpm)) {
        ESP_LOGW(TAG, "engine_rpm is not in this dictionary; leaving its default waveform");
    }

    SimSlotConfig coolant;
    coolant.min = 60.0f;
    coolant.max = 104.0f;
    coolant.period_ms = 60000;
    coolant.waveform = Waveform::TRIANGLE;
    if (!g_source.configure_signal("coolant_c", coolant)) {
        ESP_LOGW(TAG, "coolant_c is not in this dictionary; leaving its default waveform");
    }

    SimSlotConfig speed;
    speed.min = 0.0f;
    speed.max = 180.0f;
    speed.period_ms = 23000;
    speed.waveform = Waveform::TRIANGLE;
    if (!g_source.configure_signal("vehicle_speed", speed)) {
        ESP_LOGW(TAG, "vehicle_speed is not in this dictionary; leaving its default waveform");
    }
}

// Parses and binds the embedded dictionary.
//
// In step 5 the bytes and the expected identity both arrive over authenticated `ctl`, and
// bind_to() is handed the identity from the JoinAccept. Here there is no radio, so the
// dictionary is bound to the identity it computes for itself. THAT IS THE ONE THING IN THIS
// FILE THAT IS NOT PRODUCTION SHAPED, and it is called out rather than hidden, because
// "bound to whatever it happened to hash to" is exactly the check invariant 1 exists to
// make impossible.
bool load_embedded_dictionary() {
    const std::size_t length =
        static_cast<std::size_t>(SIGDICT_CANONICAL_END - SIGDICT_CANONICAL_START);
    const ParseStatus status = g_dictionary.parse(SIGDICT_CANONICAL_START, length);
    if (status != ParseStatus::OK) {
        g_dictionary_status = parse_status_name(status);
        ESP_LOGE(TAG, "embedded dictionary refused: %s", g_dictionary_status);
        return false;
    }
    if (!g_dictionary.bind_to(g_dictionary.identity(), DEMO_DICT_ID)) {
        g_dictionary_status = "failed to bind";
        ESP_LOGE(TAG, "embedded dictionary failed to bind");
        return false;
    }
    g_dictionary_status = "bound";

    char identity_hex[(2 * obduck::crypto::SHA256_DIGEST_BYTES) + 1];
    static const char DIGITS[] = "0123456789abcdef";
    for (std::size_t index = 0; index < obduck::crypto::SHA256_DIGEST_BYTES; index++) {
        identity_hex[index * 2] = DIGITS[(g_dictionary.identity()[index] >> 4) & 0x0Fu];
        identity_hex[(index * 2) + 1] = DIGITS[g_dictionary.identity()[index] & 0x0Fu];
    }
    identity_hex[sizeof(identity_hex) - 1] = '\0';

    ESP_LOGI(TAG, "dictionary '%s' rev %u: %u signals, %u groups, provisional=%d",
             g_dictionary.name(), static_cast<unsigned>(g_dictionary.revision()),
             static_cast<unsigned>(g_dictionary.signal_count()),
             static_cast<unsigned>(g_dictionary.group_count()),
             g_dictionary.is_provisional() ? 1 : 0);
    ESP_LOGI(TAG, "dictionary identity %s", identity_hex);
    return true;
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

void log_display_failed_notice() {
    ESP_LOGE(TAG, "display did not come up: running without it. The reason is earlier in "
                  "this log, or reset the board to see it again.");
}

void find_stale_hold_group() {
    const SignalDescriptor* descriptor =
        g_dictionary.descriptor_for_slot(g_dictionary.slot_for_name(STALE_HOLD_SIGNAL));
    if (descriptor == nullptr) {
        ESP_LOGW(TAG, "%s is not in this dictionary: the stale-group demo is off",
                 STALE_HOLD_SIGNAL);
        return;
    }
    g_stale_hold_group = descriptor->group_index;
}

// Holds one group stale by not publishing it. The frames keep flowing and simply stop
// mentioning it, which is the case a frame-level timeout cannot see (invariant 2).
void drive_stale_hold(uint32_t now) {
    if (g_stale_hold_group == GROUP_INVALID) {
        return;
    }
    const bool hold = hold_window_active(now, STALE_HOLD_PERIOD_MS, STALE_HOLD_DURATION_MS);
    if (hold == g_stale_hold_engaged) {
        return;
    }
    g_stale_hold_engaged = hold;
    g_source.set_group_enabled(g_stale_hold_group, !hold);
    ESP_LOGI(TAG, "stale-group demo: %s %s's acquisition group", hold ? "holding" : "releasing",
             STALE_HOLD_SIGNAL);
}

void report_status() {
    ESP_LOGI(TAG, "status: dictionary %s; internal RAM free %u B (lowest %u B, largest DMA block "
                  "%u B), stack free %u B",
             g_dictionary_status,
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
             static_cast<unsigned>(
                 heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)),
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

// One pass of the pipeline: simulate, encode, decode, apply, evaluate.
//
// The encode/decode round trip is not ceremony. It means the bring-up exercises the same RT
// body a real Hub will publish, so step 5 replaces one function - where the bytes come from
// - rather than discovering that the display path never saw a wire format.
void tick(uint32_t now) {
    drive_stale_hold(now);

    SampleGroup samples[MAX_ACQUISITION_GROUPS];
    const std::size_t count = g_source.sample(now, samples, MAX_ACQUISITION_GROUPS);

    if (count > 0) {
        obduck::wire::RtGroup groups[MAX_ACQUISITION_GROUPS];
        for (std::size_t index = 0; index < count; index++) {
            groups[index] = to_rt_group(samples[index]);
        }

        obduck::wire::RtBodyHeader header;
        header.dict_id = DEMO_DICT_ID;
        header.topic_id = DEMO_TOPIC_ID;
        header.t_us = static_cast<uint64_t>(now) * 1000u;
        header.group_count = static_cast<uint8_t>(count);

        uint8_t body[256];
        std::size_t body_length = 0;
        if (obduck::wire::encode_rt_body(header, groups, count, body, sizeof(body),
                                         body_length) == obduck::wire::RtEncodeStatus::OK) {
            obduck::wire::RtReader reader;
            if (reader.parse(body, body_length) == obduck::wire::RtDecodeStatus::OK) {
                g_snapshot.note_frame(now);
                for (std::size_t index = 0; index < reader.group_count(); index++) {
                    obduck::wire::RtGroup decoded;
                    if (reader.group_at(index, decoded)) {
                        apply_rt_group(g_snapshot, g_dictionary, reader.header(), decoded, now);
                    }
                }
            }
        }
    }

    if (g_pixel_shift.advance(now)) {
        g_interpreter.set_pixel_shift(g_pixel_shift.shift_x(), g_pixel_shift.shift_y());
        ESP_LOGI(TAG, "burn-in shift to (%d, %d)", static_cast<int>(g_pixel_shift.shift_x()),
                 static_cast<int>(g_pixel_shift.shift_y()));
    }

    RenderPlan plan;
    g_interpreter.evaluate(g_snapshot, now, plan);

    if (g_display_ready) {
        obduck_gauge::display::lvgl_apply(plan);
        obduck_gauge::display::lvgl_tick();
        handle_display_action();
    } else {
        // No display. Report the plan instead of drawing it, once a second, so a bring-up
        // run on a bare board still says what a screen would have shown.
        static uint32_t last_report_ms = 0;
        if (now - last_report_ms >= 1000) {
            last_report_ms = now;
            ESP_LOGI(TAG, "screen %s, %u/%u widgets dirty", screen_state_name(plan.screen),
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
    ESP_LOGI(TAG, "OBDuck Gauge - step 3 bring-up, simulated values, no radio");

    // The product stack first, so a Gauge whose display never comes up can still be
    // provisioned. Nothing in this path touches the display, and no GPIO of the panel or
    // touch controller is configured by it.
    obduck::product_stack::Config product;
    product.device_kind = obduck::usb_protocol::DEVICE_ROLE_GAUGE;
    product.bundle_role = obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE;
    product.hardware = GAUGE_HARDWARE_STRING;
    product.task_name = "gauge_product";
    product.output = &obduck_gauge::usb::product_output();
    if (!obduck::product_stack::start(product)) {
        ESP_LOGE(TAG, "product protocol did not start");
    }
    if (!obduck_gauge::usb::start(&obduck::product_stack::received,
                                  &obduck::product_stack::line_state)) {
        ESP_LOGE(TAG, "USB did not start; no Console product interface");
    }

    if (!load_embedded_dictionary()) {
        // Invariant 1. A Gauge with no dictionary it can prove it understands does not fall
        // back to something plausible; it renders nothing and says why.
        ESP_LOGE(TAG, "no renderable dictionary: rendering nothing (invariant 1)");
    }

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

    build_demo_layout(profile);
    g_source.attach(g_dictionary);
    configure_demo_waveforms();
    find_stale_hold_group();

    const LayoutValidationResult layout_status = g_interpreter.set_layout(g_layout);
    if (!layout_status.ok()) {
        ESP_LOGE(TAG, "demo layout refused: %s", layout_validation_error_name(layout_status.error));
        return;
    }
    g_interpreter.set_dictionary(&g_dictionary);
    g_pixel_shift.configure(DEFAULT_PIXEL_SHIFT_RADIUS, BRINGUP_PIXEL_SHIFT_PERIOD_MS);
    g_pixel_shift.advance(now_ms());

    ESP_LOGI(TAG, "%u of %u widgets resolved through the dictionary",
             static_cast<unsigned>(g_interpreter.resolved_widget_count()),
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
