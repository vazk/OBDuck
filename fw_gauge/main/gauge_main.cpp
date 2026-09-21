// Gauge (device C) application entry point - MVP-PLAN.md step 3, bring-up with simulated
// values.
//
// WHAT IS AND IS NOT IN THIS FILE
//
// Nothing here decides what a gauge shows. The runtime dictionary, the layout interpreter,
// freshness, the burn-in policy and the simulated source all live in
// lib_firmware/components/gauge_ui and are covered by 79 host test cases. This file wires
// them together, hands the resulting RenderPlan to the display layer, and does the one job
// that genuinely needs a board.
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

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <cstring>

#if defined(OBDUCK_GAUGE_DISPLAY)
#include "display/gauge_lvgl.hpp"
#endif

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

SignalDictionary g_dictionary;
SignalSnapshot g_snapshot;
SimulatedSource g_source;
LayoutInterpreter g_interpreter;
PixelShift g_pixel_shift;
DisplayLayout g_layout;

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
void build_demo_layout() {
    g_layout = DisplayLayout();
    g_layout.display_profile = DisplayProfileId::WAVESHARE_143_SH8601;
    g_layout.follow_group = false;

    for (WidgetKind kind : {WidgetKind::DIAL, WidgetKind::NUMBER, WidgetKind::BAR,
                            WidgetKind::LAMP}) {
        GaugeStyle style;
        style.kind = kind;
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
        ESP_LOGE(TAG, "embedded dictionary refused: %s", parse_status_name(status));
        return false;
    }
    if (!g_dictionary.bind_to(g_dictionary.identity(), DEMO_DICT_ID)) {
        ESP_LOGE(TAG, "embedded dictionary failed to bind");
        return false;
    }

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

#if defined(OBDUCK_GAUGE_DISPLAY)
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
#endif

// One pass of the pipeline: simulate, encode, decode, apply, evaluate.
//
// The encode/decode round trip is not ceremony. It means the bring-up exercises the same RT
// body a real Hub will publish, so step 5 replaces one function - where the bytes come from
// - rather than discovering that the display path never saw a wire format.
void tick(uint32_t now) {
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

#if defined(OBDUCK_GAUGE_DISPLAY)
    obduck_gauge::display::lvgl_apply(plan);
    obduck_gauge::display::lvgl_tick();
    handle_display_action();
#else
    // No display stack in this build. Report the plan instead of drawing it, once a second,
    // so a bring-up run on a bare board still says what a screen would have shown.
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
#endif
}

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "OBDuck Gauge - step 3 bring-up, simulated values, no radio");

    if (!load_embedded_dictionary()) {
        // Invariant 1. A Gauge with no dictionary it can prove it understands does not fall
        // back to something plausible; it renders nothing and says why.
        ESP_LOGE(TAG, "no renderable dictionary: rendering nothing (invariant 1)");
    }

    build_demo_layout();
    g_source.attach(g_dictionary);
    configure_demo_waveforms();

    const LayoutValidationResult layout_status = g_interpreter.set_layout(g_layout);
    if (!layout_status.ok()) {
        ESP_LOGE(TAG, "demo layout refused: %s", layout_validation_error_name(layout_status.error));
        return;
    }
    g_interpreter.set_dictionary(&g_dictionary);
    g_pixel_shift.configure(DEFAULT_PIXEL_SHIFT_RADIUS, DEFAULT_PIXEL_SHIFT_PERIOD_MS);
    g_pixel_shift.advance(now_ms());

    ESP_LOGI(TAG, "%u of %u widgets resolved through the dictionary",
             static_cast<unsigned>(g_interpreter.resolved_widget_count()),
             static_cast<unsigned>(g_interpreter.current_view().widget_count));

#if defined(OBDUCK_GAUGE_DISPLAY)
    ESP_ERROR_CHECK(obduck_gauge::display::lvgl_init());
    ESP_ERROR_CHECK(obduck_gauge::display::lvgl_build_view(g_interpreter.current_view()));
#else
    ESP_LOGW(TAG, "built without the display stack: see fw_gauge/README.md");
#endif

    while (true) {
        tick(now_ms());
        vTaskDelay(pdMS_TO_TICKS(TICK_PERIOD_MS));
    }
}
