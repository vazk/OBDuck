// Format 2's channel logic in the interpreter (D-100, rollout/execution/04-gauge-v2.md GV3):
// every channel converted, unit-checked and judged fresh on its own; widget state from channel
// state; warning, scale ends, peak hold; and the strip, gforce and xy histories, kept for every
// widget of the layout across a swipe.
//
// Invariant 2 runs through all of it. The last tests sweep every kind and every channel: a
// channel whose acquisition group is stale never reaches the plan as a value, and on gforce
// and xy neither does the other channel.
//
// Frames keep arriving in every test here, as gauge_freshness_test insists: a group goes stale
// because the frames stop carrying it, never because the feed stops.

#include "gauge_test_support.hpp"

#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck/gauge_ui/records.hpp"
#include "obduck_test.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace obduck::gauge_ui;
using obduck::gauge_ui_test::canonical_text_with_appended_signal;
using obduck::gauge_ui_test::committed_canonical_text;
using obduck::gauge_ui_test::load_and_bind;

namespace {

constexpr uint8_t DICT_ID = 9;
constexpr uint8_t TOPIC_ID = 1;

// The committed dictionary with two g signals appended to passive_vehicle, as slots 8 and 9,
// for gforce. Appended, as signals.yaml would add them, leaving slots 0 to 7 where they were.
std::string dictionary_text() {
    std::string text = canonical_text_with_appended_signal(
        committed_canonical_text(), "008", "lateral_g", "g", "passive_vehicle", "200");
    return canonical_text_with_appended_signal(text, "009", "longitudinal_g", "g",
                                               "passive_vehicle", "200");
}

// A fixture that cannot be built aborts: a test that carried on would assert nothing.
void require(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "fixture: %s\n", what);
        std::abort();
    }
}

uint8_t slot_of(const SignalDictionary& dictionary, const char* name) {
    const uint8_t slot = dictionary.slot_for_name(name);
    require(slot != SLOT_INVALID, name);
    return slot;
}

uint8_t group_of(const SignalDictionary& dictionary, const char* name) {
    return dictionary.descriptor_for_slot(slot_of(dictionary, name))->group_index;
}

// One frame at `now_ms` carrying every group but `skip_group`, each with all its members, from
// `values` (indexed by slot). A group left out keeps ageing.
void publish_groups(SignalSnapshot& snapshot, const SignalDictionary& dictionary,
                    const float* values, uint32_t now_ms, uint8_t skip_group = GROUP_INVALID) {
    snapshot.note_frame(now_ms);
    for (uint8_t group = 0; group < MAX_ACQUISITION_GROUPS; group++) {
        if (group == skip_group) {
            continue;
        }
        uint16_t present = 0;
        for (uint8_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot++) {
            const SignalDescriptor* descriptor = dictionary.descriptor_for_slot(slot);
            if (descriptor != nullptr && descriptor->status == SignalStatus::ACTIVE &&
                descriptor->group_index == group) {
                present = static_cast<uint16_t>(present | (1u << slot));
            }
        }
        if (present == 0) {
            continue;
        }
        OBDUCK_CHECK(snapshot.apply_group(dictionary, dictionary.dict_id(), TOPIC_ID, 0, present,
                                          values, now_ms) == IngestStatus::OK);
    }
}

// One group's members named in `slots`, the others of that group dropped by the sender: they
// render NO_DATA until sent again (D-063).
void publish_only(SignalSnapshot& snapshot, const SignalDictionary& dictionary,
                  const float* values, uint16_t present, uint32_t now_ms) {
    snapshot.note_frame(now_ms);
    OBDUCK_CHECK(snapshot.apply_group(dictionary, dictionary.dict_id(), TOPIC_ID, 0, present,
                                      values, now_ms) == IngestStatus::OK);
}

void copy_text(char* destination, std::size_t capacity, const char* text) {
    const std::size_t length = std::strlen(text);
    OBDUCK_CHECK(length + 1 <= capacity);
    std::memcpy(destination, text, length + 1);
}

Channel channel_of(const char* signal_name, const char* source_unit, DisplayUnit unit,
                   float minimum, float maximum) {
    Channel channel;
    copy_text(channel.label, sizeof(channel.label), signal_name[0] == 'e' ? "RPM" : "CH");
    copy_text(channel.signal_name, sizeof(channel.signal_name), signal_name);
    copy_text(channel.source_unit, sizeof(channel.source_unit), source_unit);
    channel.unit = unit;
    channel.minimum = minimum;
    channel.maximum = maximum;
    return channel;
}

Channel lamp_channel(const char* signal_name) {
    Channel channel;
    copy_text(channel.signal_name, sizeof(channel.signal_name), signal_name);
    copy_text(channel.source_unit, sizeof(channel.source_unit), "bool");
    channel.gain = 0.0f;
    channel.minimum = 0.0f;
    channel.maximum = 0.0f;
    return channel;
}

Widget widget_of(WidgetKind kind, uint8_t flags = WIDGET_FLAG_SHOW_VALUE | WIDGET_FLAG_SHOW_LABEL,
                 uint16_t param = 0) {
    Widget widget;
    widget.kind = kind;
    widget.x = 100;
    widget.y = 100;
    widget.width = 200;
    widget.height = 200;
    widget.flags = flags;
    widget.param = param;
    return widget;
}

View named_view(const char* name) {
    View view;
    copy_text(view.name, sizeof(view.name), name);
    return view;
}

// A layout of `views`, checked by validate_layout() as a decoded bundle would be.
DisplayLayout layout_of(const View* views, uint8_t count) {
    DisplayLayout layout;
    layout.display_profile = DisplayProfileId::WAVESHARE_143_SH8601;
    require(layout.add_style(GaugeStyle()), "a style");
    for (uint8_t index = 0; index < count; index++) {
        require(layout.add_view(views[index]), "a view");
    }
    const LayoutValidationResult result = validate_layout(layout);
    require(result.ok(), layout_validation_error_name(result.error));
    return layout;
}

bool close_to(float actual, float expected) {
    return std::fabs(actual - expected) < 1e-3f;
}

// The fixture every test starts from: the dictionary bound, a snapshot, and slot values.
struct Rig {
    SignalDictionary dictionary;
    SignalSnapshot snapshot;
    LayoutInterpreter interpreter;
    RenderPlan plan;
    float values[MAX_SLOTS_PER_TOPIC] = {};

    Rig() {
        load_and_bind(dictionary, dictionary_text(), DICT_ID);
    }

    void set(const char* name, float value) {
        values[slot_of(dictionary, name)] = value;
    }

    void feed(uint32_t now_ms, uint8_t skip_group = GROUP_INVALID) {
        publish_groups(snapshot, dictionary, values, now_ms, skip_group);
    }

    const RenderPlan& evaluate(uint32_t now_ms) {
        interpreter.evaluate(snapshot, now_ms, plan);
        return plan;
    }
};

}  // namespace

OBDUCK_TEST(every_channel_converts_by_its_own_gain_and_offset) {
    Rig rig;
    // Boost in bar from map_kpa, and coolant in degrees Fahrenheit, on one dual.
    Channel channels[2] = {
        channel_of("map_kpa", "kPa", DisplayUnit::BAR, -1.0f, 2.0f),
        channel_of("coolant_c", "degC", DisplayUnit::DEGF, 0.0f, 300.0f),
    };
    channels[0].gain = 0.01f;
    channels[0].offset = -1.013f;
    channels[0].decimals = 2;
    channels[1].gain = 1.8f;
    channels[1].offset = 32.0f;
    View view;
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::DUAL), channels, 2));
    rig.interpreter.set_view(view);
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("map_kpa", 150.0f);
    rig.set("coolant_c", 90.0f);
    rig.feed(0);
    const RenderPlan& plan = rig.evaluate(0);
    OBDUCK_CHECK(plan.screen == ScreenState::OK);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(plan.channel_count), 2u);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::VALUE);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(plan.widgets[0].channel_count), 2u);

    const ChannelRender* boost = plan.channel(0, 0);
    const ChannelRender* coolant = plan.channel(0, 1);
    OBDUCK_CHECK(boost->state == WidgetState::VALUE);
    OBDUCK_CHECK(close_to(boost->value, 0.487f));
    OBDUCK_CHECK_EQ(std::string(boost->unit), std::string(display_unit_text(DisplayUnit::BAR)));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(boost->decimals), 2u);
    OBDUCK_CHECK(coolant->state == WidgetState::VALUE);
    OBDUCK_CHECK(close_to(coolant->value, 194.0f));
    OBDUCK_CHECK_EQ(std::string(coolant->unit), std::string(display_unit_text(DisplayUnit::DEGF)));
    // The widget's own fields are channel 0's.
    OBDUCK_CHECK(close_to(plan.widgets[0].value, 0.487f));
    OBDUCK_CHECK_EQ(std::string(plan.widgets[0].unit),
                    std::string(display_unit_text(DisplayUnit::BAR)));
}

OBDUCK_TEST(a_second_channel_in_another_unit_is_unavailable_and_its_gain_is_never_applied) {
    Rig rig;
    Channel channels[2] = {
        channel_of("engine_rpm", "rpm", DisplayUnit::RPM, 0.0f, 8000.0f),
        // Written for psi; the dictionary carries map_kpa in kPa.
        channel_of("map_kpa", "psi", DisplayUnit::PSI, 0.0f, 30.0f),
    };
    View view;
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::DUAL), channels, 2));
    rig.interpreter.set_view(view);
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("engine_rpm", 3000.0f);
    rig.set("map_kpa", 100.0f);
    rig.feed(0);
    const RenderPlan& plan = rig.evaluate(0);
    OBDUCK_CHECK(plan.channel(0, 0)->state == WidgetState::VALUE);
    OBDUCK_CHECK(close_to(plan.channel(0, 0)->value, 3000.0f));
    OBDUCK_CHECK(plan.channel(0, 1)->state == WidgetState::UNAVAILABLE);
    OBDUCK_CHECK(std::isnan(plan.channel(0, 1)->value));
    OBDUCK_CHECK_EQ(std::string(plan.channel(0, 1)->unit), std::string(""));
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::UNAVAILABLE);
    OBDUCK_CHECK(std::isnan(plan.widgets[0].value));
    OBDUCK_CHECK(plan.screen == ScreenState::DEGRADED);
}

OBDUCK_TEST(dual_and_columns_keep_a_state_per_channel) {
    Rig rig;
    Channel dual[2] = {
        channel_of("engine_rpm", "rpm", DisplayUnit::RPM, 0.0f, 8000.0f),
        channel_of("vehicle_speed", "kph", DisplayUnit::KPH, 0.0f, 300.0f),
    };
    Channel columns[2] = {
        channel_of("coolant_c", "degC", DisplayUnit::DEGC, 0.0f, 150.0f),
        channel_of("intake_air_c", "degC", DisplayUnit::DEGC, 0.0f, 150.0f),
    };
    View view;
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::DUAL), dual, 2));
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::COLUMNS), columns, 2));
    rig.interpreter.set_view(view);
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("engine_rpm", 3000.0f);
    rig.set("vehicle_speed", 80.0f);
    rig.set("coolant_c", 90.0f);
    rig.set("intake_air_c", 30.0f);
    rig.feed(0);
    OBDUCK_CHECK(rig.evaluate(0).screen == ScreenState::OK);

    // passive_vehicle stops arriving; polled_obd arrives without intake_air_c.
    rig.feed(300, group_of(rig.dictionary, "vehicle_speed"));
    publish_only(rig.snapshot, rig.dictionary, rig.values,
                 static_cast<uint16_t>(1u << slot_of(rig.dictionary, "coolant_c")), 300);
    const RenderPlan& plan = rig.evaluate(300);

    OBDUCK_CHECK(plan.channel(0, 0)->state == WidgetState::VALUE);
    OBDUCK_CHECK(close_to(plan.channel(0, 0)->value, 3000.0f));
    OBDUCK_CHECK(plan.channel(0, 1)->state == WidgetState::NO_DATA);
    OBDUCK_CHECK(std::isnan(plan.channel(0, 1)->value));
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::NO_DATA);

    OBDUCK_CHECK(plan.channel(1, 0)->state == WidgetState::VALUE);
    OBDUCK_CHECK(close_to(plan.channel(1, 0)->value, 90.0f));
    OBDUCK_CHECK(plan.channel(1, 1)->state == WidgetState::NO_DATA);
    OBDUCK_CHECK(std::isnan(plan.channel(1, 1)->value));
    OBDUCK_CHECK(plan.widgets[1].state == WidgetState::NO_DATA);
    OBDUCK_CHECK(plan.screen == ScreenState::DEGRADED);
}

OBDUCK_TEST(gforce_and_xy_are_no_data_when_either_channel_is) {
    Rig rig;
    Channel gforce[2] = {
        channel_of("lateral_g", "g", DisplayUnit::G, -2.0f, 2.0f),
        channel_of("longitudinal_g", "g", DisplayUnit::G, -2.0f, 2.0f),
    };
    Channel xy[2] = {
        channel_of("engine_rpm", "rpm", DisplayUnit::RPM, 0.0f, 8000.0f),
        channel_of("map_kpa", "kPa", DisplayUnit::KPA, 0.0f, 250.0f),
    };
    View view;
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::GFORCE), gforce, 2));
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::XY), xy, 2));
    rig.interpreter.set_view(view);
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("lateral_g", 0.4f);
    rig.set("longitudinal_g", -0.3f);
    rig.set("engine_rpm", 3000.0f);
    rig.set("map_kpa", 120.0f);
    rig.feed(0);
    const RenderPlan& fresh = rig.evaluate(0);
    OBDUCK_CHECK(fresh.widgets[0].state == WidgetState::VALUE);
    OBDUCK_CHECK(fresh.widgets[1].state == WidgetState::VALUE);
    OBDUCK_CHECK(close_to(fresh.channel(0, 1)->value, -0.3f));

    // passive_vehicle arrives without longitudinal_g; passive_engine (the x axis) goes stale.
    rig.feed(300, group_of(rig.dictionary, "engine_rpm"));
    const uint16_t lateral_only = static_cast<uint16_t>(
        (1u << slot_of(rig.dictionary, "vehicle_speed")) |
        (1u << slot_of(rig.dictionary, "lateral_g")));
    publish_only(rig.snapshot, rig.dictionary, rig.values, lateral_only, 300);
    const RenderPlan& plan = rig.evaluate(300);

    for (uint8_t widget = 0; widget < 2; widget++) {
        OBDUCK_CHECK(plan.widgets[widget].state == WidgetState::NO_DATA);
        OBDUCK_CHECK(std::isnan(plan.widgets[widget].value));
        for (uint8_t channel = 0; channel < 2; channel++) {
            // The fresh half is not a reading either: no dot from one axis.
            OBDUCK_CHECK(plan.channel(widget, channel)->state == WidgetState::NO_DATA);
            OBDUCK_CHECK(std::isnan(plan.channel(widget, channel)->value));
        }
    }
}

OBDUCK_TEST(dirty_epsilon_is_per_channel_against_the_value_last_marked_for_repaint) {
    Rig rig;
    Channel columns[2] = {
        channel_of("coolant_c", "degC", DisplayUnit::DEGC, 0.0f, 150.0f),
        channel_of("intake_air_c", "degC", DisplayUnit::DEGC, 0.0f, 150.0f),
    };
    columns[0].dirty_epsilon = 1.0f;
    columns[1].dirty_epsilon = 1.0f;
    View view;
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::COLUMNS), columns, 2));
    rig.interpreter.set_view(view);
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("coolant_c", 90.0f);
    rig.set("intake_air_c", 30.0f);
    rig.feed(0);
    OBDUCK_CHECK(rig.evaluate(0).widgets[0].dirty);

    rig.set("intake_air_c", 30.6f);
    rig.feed(100);
    const RenderPlan& small = rig.evaluate(100);
    OBDUCK_CHECK(!small.channel(0, 1)->dirty);
    OBDUCK_CHECK(!small.widgets[0].dirty);

    // A second small step: 1.2 from what was painted, though 0.6 from the last plan.
    rig.set("intake_air_c", 31.2f);
    rig.feed(200);
    const RenderPlan& moved = rig.evaluate(200);
    OBDUCK_CHECK(!moved.channel(0, 0)->dirty);
    OBDUCK_CHECK(moved.channel(0, 1)->dirty);
    OBDUCK_CHECK(moved.widgets[0].dirty);
}

OBDUCK_TEST(warning_is_per_channel_with_two_percent_hysteresis_and_says_when_it_began) {
    Rig rig;
    Channel channels[2] = {
        channel_of("engine_rpm", "rpm", DisplayUnit::RPM, 0.0f, 8000.0f),
        channel_of("vehicle_speed", "kph", DisplayUnit::KPH, 0.0f, 300.0f),
    };
    channels[0].has_warn_hi = true;
    channels[0].warn_hi = 6500.0f;  // leaves at 6340: 2 % of 8000 is 160
    channels[1].has_warn_lo = true;
    channels[1].warn_lo = 20.0f;
    View view;
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::DUAL), channels, 2));
    rig.interpreter.set_view(view);
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("engine_rpm", 6000.0f);
    rig.set("vehicle_speed", 50.0f);
    rig.feed(0);
    OBDUCK_CHECK(!rig.evaluate(0).channel(0, 0)->warning);

    rig.set("engine_rpm", 6600.0f);
    rig.feed(100);
    const RenderPlan& entered = rig.evaluate(100);
    OBDUCK_CHECK(entered.channel(0, 0)->warning);
    OBDUCK_CHECK_EQ(entered.channel(0, 0)->warning_since_ms, 100u);
    OBDUCK_CHECK(entered.channel(0, 0)->dirty);
    OBDUCK_CHECK(!entered.channel(0, 1)->warning);
    OBDUCK_CHECK(!entered.channel(0, 1)->dirty);

    rig.set("engine_rpm", 6400.0f);
    rig.feed(200);
    const RenderPlan& inside = rig.evaluate(200);
    OBDUCK_CHECK(inside.channel(0, 0)->warning);
    OBDUCK_CHECK_EQ(inside.channel(0, 0)->warning_since_ms, 100u);
    // The renderer times the blink from the plan's clock.
    OBDUCK_CHECK_EQ(inside.now_ms, 200u);
    OBDUCK_CHECK(inside.now_ms < inside.channel(0, 0)->warning_since_ms + WARNING_BLINK_MS);

    rig.set("engine_rpm", 6340.0f);
    rig.feed(300);
    const RenderPlan& cleared = rig.evaluate(300);
    OBDUCK_CHECK(!cleared.channel(0, 0)->warning);
    OBDUCK_CHECK(cleared.channel(0, 0)->dirty);

    rig.set("vehicle_speed", 10.0f);
    rig.feed(400);
    const RenderPlan& low = rig.evaluate(400);
    OBDUCK_CHECK(low.channel(0, 1)->warning);
    OBDUCK_CHECK_EQ(low.channel(0, 1)->warning_since_ms, 400u);

    // NO_DATA is not a warning; a value past the threshold coming back enters it afresh.
    rig.feed(700, group_of(rig.dictionary, "vehicle_speed"));
    const RenderPlan& stale = rig.evaluate(700);
    OBDUCK_CHECK(stale.channel(0, 1)->state == WidgetState::NO_DATA);
    OBDUCK_CHECK(!stale.channel(0, 1)->warning);
    rig.feed(800);
    const RenderPlan& back = rig.evaluate(800);
    OBDUCK_CHECK(back.channel(0, 1)->warning);
    OBDUCK_CHECK_EQ(back.channel(0, 1)->warning_since_ms, 800u);
}

OBDUCK_TEST(columns_judges_every_column_by_channel_0s_thresholds) {
    Rig rig;
    Channel columns[2] = {
        channel_of("coolant_c", "degC", DisplayUnit::DEGC, 0.0f, 150.0f),
        channel_of("intake_air_c", "degC", DisplayUnit::DEGC, 0.0f, 150.0f),
    };
    columns[0].has_warn_hi = true;
    columns[0].warn_hi = 100.0f;
    View view;
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::COLUMNS), columns, 2));
    rig.interpreter.set_view(view);
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("coolant_c", 50.0f);
    rig.set("intake_air_c", 110.0f);
    rig.feed(0);
    const RenderPlan& plan = rig.evaluate(0);
    OBDUCK_CHECK(!plan.channel(0, 0)->warning);
    OBDUCK_CHECK(plan.channel(0, 1)->warning);
}

OBDUCK_TEST(lamp_and_gforce_never_warn) {
    // display_bundle refuses thresholds on both; set_view() does not validate, so the
    // interpreter must not read them either.
    Rig rig;
    Channel lamp = lamp_channel("mil_on");
    lamp.has_warn_hi = true;
    lamp.warn_hi = 0.5f;
    Channel gforce[2] = {
        channel_of("lateral_g", "g", DisplayUnit::G, -2.0f, 2.0f),
        channel_of("longitudinal_g", "g", DisplayUnit::G, -2.0f, 2.0f),
    };
    gforce[0].has_warn_hi = true;
    gforce[0].warn_hi = 1.0f;
    View view;
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::LAMP), &lamp, 1));
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::GFORCE), gforce, 2));
    rig.interpreter.set_view(view);
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("mil_on", 1.0f);
    rig.set("lateral_g", 1.5f);
    rig.feed(0);
    const RenderPlan& plan = rig.evaluate(0);
    OBDUCK_CHECK(plan.channel(0, 0)->state == WidgetState::VALUE);
    OBDUCK_CHECK(!plan.channel(0, 0)->warning);
    OBDUCK_CHECK(plan.channel(0, 0)->beyond == ScaleEnd::INSIDE);
    OBDUCK_CHECK(plan.channel(1, 0)->state == WidgetState::VALUE);
    OBDUCK_CHECK(!plan.channel(1, 0)->warning);
}

OBDUCK_TEST(a_value_beyond_a_scale_end_is_flagged_and_keeps_its_true_number) {
    Rig rig;
    OneChannelWidget dial = make_widget("engine_rpm", "rpm", WidgetKind::DIAL, 0.0f, 8000.0f);
    dial.channel.dirty_epsilon = 2000.0f;
    OneChannelWidget number = make_widget("coolant_c", "degC", WidgetKind::NUMBER, -40.0f, 150.0f);
    View view;
    OBDUCK_CHECK(add_widget(view, dial));
    OBDUCK_CHECK(add_widget(view, number));
    rig.interpreter.set_view(view);
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("engine_rpm", 7999.0f);
    rig.set("coolant_c", -50.0f);
    rig.feed(0);
    const RenderPlan& first = rig.evaluate(0);
    OBDUCK_CHECK(first.channel(0, 0)->beyond == ScaleEnd::INSIDE);
    OBDUCK_CHECK(first.channel(1, 0)->beyond == ScaleEnd::BELOW);
    OBDUCK_CHECK(close_to(first.channel(1, 0)->value, -50.0f));

    // 2 rpm is far under the dial's epsilon, but crossing the end is a change worth painting.
    rig.set("engine_rpm", 8001.0f);
    rig.feed(100);
    const RenderPlan& over = rig.evaluate(100);
    OBDUCK_CHECK(over.channel(0, 0)->beyond == ScaleEnd::ABOVE);
    OBDUCK_CHECK(close_to(over.channel(0, 0)->value, 8001.0f));
    OBDUCK_CHECK(over.channel(0, 0)->dirty);
    OBDUCK_CHECK(close_to(over.widgets[0].value, 8001.0f));

    rig.set("engine_rpm", 8000.0f);
    rig.feed(200);
    OBDUCK_CHECK(rig.evaluate(200).channel(0, 0)->beyond == ScaleEnd::INSIDE);
}

OBDUCK_TEST(peak_hold_survives_a_view_change_stays_in_no_data_and_resets_on_request) {
    Rig rig;
    View gauges = named_view("Gauges");
    Channel rpm = channel_of("engine_rpm", "rpm", DisplayUnit::RPM, 0.0f, 8000.0f);
    Channel speed = channel_of("vehicle_speed", "kph", DisplayUnit::KPH, 0.0f, 300.0f);
    const uint8_t peak = WIDGET_FLAG_SHOW_VALUE | WIDGET_FLAG_SHOW_PEAK;
    OBDUCK_CHECK(gauges.add(widget_of(WidgetKind::DIAL, peak), &rpm, 1));
    OBDUCK_CHECK(gauges.add(widget_of(WidgetKind::NUMBER, peak), &speed, 1));
    OBDUCK_CHECK(gauges.add(widget_of(WidgetKind::STRIP, peak), &rpm, 1));
    // A bar keeps no peak, and a number does not unless asked.
    OBDUCK_CHECK(gauges.add(widget_of(WidgetKind::BAR, peak), &rpm, 1));
    OBDUCK_CHECK(gauges.add(widget_of(WidgetKind::NUMBER), &speed, 1));
    View other = named_view("Other");
    Channel coolant = channel_of("coolant_c", "degC", DisplayUnit::DEGC, 0.0f, 150.0f);
    OBDUCK_CHECK(other.add(widget_of(WidgetKind::NUMBER), &coolant, 1));
    const View views[2] = {gauges, other};
    const DisplayLayout layout = layout_of(views, 2);
    OBDUCK_CHECK(rig.interpreter.set_layout(layout).ok());
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("vehicle_speed", 40.0f);
    const float rpms[] = {3000.0f, 5000.0f, 4000.0f};
    uint32_t now = 0;
    for (float value : rpms) {
        rig.set("engine_rpm", value);
        rig.feed(now);
        rig.evaluate(now);
        now += 50;
    }
    OBDUCK_CHECK(close_to(rig.plan.channel(0, 0)->peak, 5000.0f));
    OBDUCK_CHECK(close_to(rig.plan.channel(1, 0)->peak, 40.0f));
    OBDUCK_CHECK(close_to(rig.plan.channel(2, 0)->peak, 5000.0f));
    OBDUCK_CHECK(std::isnan(rig.plan.channel(3, 0)->peak));
    OBDUCK_CHECK(std::isnan(rig.plan.channel(4, 0)->peak));

    // Swiped away, the record keeps running; swiped back, it is there.
    OBDUCK_CHECK(rig.interpreter.select_view(1));
    rig.set("engine_rpm", 6000.0f);
    rig.feed(now);
    rig.evaluate(now);
    now += 50;
    OBDUCK_CHECK(rig.interpreter.select_view(0));
    rig.set("engine_rpm", 2000.0f);
    rig.feed(now);
    rig.evaluate(now);
    OBDUCK_CHECK(close_to(rig.plan.channel(0, 0)->value, 2000.0f));
    OBDUCK_CHECK(close_to(rig.plan.channel(0, 0)->peak, 6000.0f));

    // A record stays during NO_DATA.
    now += 300;
    rig.feed(now, group_of(rig.dictionary, "engine_rpm"));
    rig.evaluate(now);
    OBDUCK_CHECK(rig.plan.channel(0, 0)->state == WidgetState::NO_DATA);
    OBDUCK_CHECK(std::isnan(rig.plan.channel(0, 0)->value));
    OBDUCK_CHECK(close_to(rig.plan.channel(0, 0)->peak, 6000.0f));

    // Nothing drawn from a signal while BLOCKED; the record is still there after.
    rig.interpreter.set_dictionary(nullptr);
    rig.evaluate(now);
    OBDUCK_CHECK(rig.plan.channel(0, 0)->state == WidgetState::BLOCKED);
    OBDUCK_CHECK(std::isnan(rig.plan.channel(0, 0)->peak));
    rig.interpreter.set_dictionary(&rig.dictionary);
    rig.evaluate(now);
    OBDUCK_CHECK(close_to(rig.plan.channel(0, 0)->peak, 6000.0f));

    // "Reset peaks", from the menu.
    rig.interpreter.reset_peaks();
    rig.evaluate(now);
    OBDUCK_CHECK(std::isnan(rig.plan.channel(0, 0)->peak));
    OBDUCK_CHECK(rig.plan.channel(0, 0)->dirty);
    now += 50;
    rig.feed(now);
    rig.evaluate(now);
    OBDUCK_CHECK(close_to(rig.plan.channel(0, 0)->peak, 2000.0f));

    // A new layout starts with none, as power-on does.
    OBDUCK_CHECK(rig.interpreter.set_layout(layout).ok());
    rig.set("engine_rpm", 1000.0f);
    now += 50;
    rig.feed(now);
    rig.evaluate(now);
    OBDUCK_CHECK(close_to(rig.plan.channel(0, 0)->peak, 1000.0f));
    // Nothing is stored: an interpreter just constructed, as at power-on, holds no peak.
    LayoutInterpreter powered_on;
    OBDUCK_CHECK(powered_on.set_layout(layout).ok());
    powered_on.set_dictionary(&rig.dictionary);
    const SignalSnapshot nothing_yet;
    RenderPlan fresh;
    powered_on.evaluate(nothing_yet, now, fresh);
    OBDUCK_CHECK(fresh.channel(0, 0)->state == WidgetState::NO_DATA);
    OBDUCK_CHECK(std::isnan(fresh.channel(0, 0)->peak));
}

OBDUCK_TEST(a_strip_samples_on_the_gauges_clock_and_keeps_scrolling_behind_a_swipe) {
    Rig rig;
    View trace = named_view("Trace");
    Channel rpm = channel_of("engine_rpm", "rpm", DisplayUnit::RPM, 0.0f, 8000.0f);
    rpm.dirty_epsilon = 25.0f;
    // A 10 s window: a sample every 166.7 ms.
    OBDUCK_CHECK(trace.add(widget_of(WidgetKind::STRIP, WIDGET_FLAG_SHOW_VALUE, 10), &rpm, 1));
    View other = named_view("Other");
    Channel speed = channel_of("vehicle_speed", "kph", DisplayUnit::KPH, 0.0f, 300.0f);
    OBDUCK_CHECK(other.add(widget_of(WidgetKind::NUMBER), &speed, 1));
    const View views[2] = {trace, other};
    OBDUCK_CHECK(rig.interpreter.set_layout(layout_of(views, 2)).ok());
    rig.interpreter.set_dictionary(&rig.dictionary);

    // Plans every 50 ms for one second, at a steady 3000 rpm: the plot repaints once per
    // sample, never once per plan.
    rig.set("engine_rpm", 3000.0f);
    std::size_t dirty_plans = 0;
    for (uint32_t now = 0; now <= 1000; now += 50) {
        rig.feed(now);
        if (rig.evaluate(now).widgets[0].dirty) {
            dirty_plans++;
        }
    }
    // Samples fall at 0, 166, 333, 500, 666, 833 and 1000; the first plan is dirty anyway.
    OBDUCK_CHECK_EQ(dirty_plans, static_cast<std::size_t>(7));
    const StripHistory* strip = rig.plan.widgets[0].strip;
    OBDUCK_CHECK(strip != nullptr);
    OBDUCK_CHECK_EQ(strip->window_ms(), 10000u);
    for (std::size_t index = STRIP_SAMPLES - 7; index < STRIP_SAMPLES; index++) {
        OBDUCK_CHECK(close_to(strip->sample(index), 3000.0f));
    }
    OBDUCK_CHECK(std::isnan(strip->sample(STRIP_SAMPLES - 8)));

    // Swiped away for a second, then back: the six samples it took meanwhile are there.
    OBDUCK_CHECK(rig.interpreter.select_view(1));
    rig.set("engine_rpm", 4000.0f);
    for (uint32_t now = 1050; now <= 2000; now += 50) {
        rig.feed(now);
        rig.evaluate(now);
        OBDUCK_CHECK(rig.plan.widgets[0].strip == nullptr);  // a number has no strip
    }
    OBDUCK_CHECK(rig.interpreter.select_view(0));
    rig.feed(2050);
    strip = rig.evaluate(2050).widgets[0].strip;
    OBDUCK_CHECK(strip != nullptr);
    OBDUCK_CHECK(close_to(strip->sample(STRIP_SAMPLES - 1), 4000.0f));
    OBDUCK_CHECK(close_to(strip->sample(STRIP_SAMPLES - 6), 4000.0f));
    OBDUCK_CHECK(close_to(strip->sample(STRIP_SAMPLES - 7), 3000.0f));

    // Stale: the plotted samples stay, and each new sample is a gap.
    for (uint32_t now = 2100; now <= 2800; now += 50) {
        rig.feed(now, group_of(rig.dictionary, "engine_rpm"));
        rig.evaluate(now);
    }
    OBDUCK_CHECK(rig.plan.widgets[0].state == WidgetState::NO_DATA);
    strip = rig.plan.widgets[0].strip;
    OBDUCK_CHECK(strip != nullptr);
    OBDUCK_CHECK(std::isnan(strip->sample(STRIP_SAMPLES - 1)));
    OBDUCK_CHECK(std::isnan(strip->sample(STRIP_SAMPLES - 2)));
    OBDUCK_CHECK(close_to(strip->sample(STRIP_SAMPLES - 6), 4000.0f));

    // BLOCKED draws nothing from a signal, plotted samples included.
    rig.interpreter.set_dictionary(nullptr);
    OBDUCK_CHECK(rig.evaluate(2850).widgets[0].strip == nullptr);
}

OBDUCK_TEST(a_gforce_drops_its_dot_and_trail_in_no_data_and_keeps_its_envelope) {
    Rig rig;
    Channel channels[2] = {
        channel_of("lateral_g", "g", DisplayUnit::G, -2.0f, 2.0f),
        channel_of("longitudinal_g", "g", DisplayUnit::G, -2.0f, 2.0f),
    };
    channels[0].dirty_epsilon = 0.02f;
    channels[1].dirty_epsilon = 0.02f;
    View view;
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::GFORCE, WIDGET_FLAG_SHOW_VALUE, 4), channels, 2));
    rig.interpreter.set_view(view);
    rig.interpreter.set_dictionary(&rig.dictionary);

    uint32_t now = 0;
    for (int step = 0; step < 6; step++) {
        rig.set("lateral_g", 0.1f * static_cast<float>(step + 1));
        rig.set("longitudinal_g", 0.0f);
        rig.feed(now);
        rig.evaluate(now);
        now += 20;
    }
    const GforceHistory* gforce = rig.plan.widgets[0].gforce;
    OBDUCK_CHECK(gforce != nullptr);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce->trail_length()), 4u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce->trail_count()), 4u);
    OBDUCK_CHECK(close_to(gforce->trail(3).x, 0.6f));
    OBDUCK_CHECK(close_to(gforce->envelope(3), 0.6f));

    // longitudinal_g dropped by the sender: no dot, no trail; the envelope is a record.
    const uint16_t lateral_only = static_cast<uint16_t>(
        (1u << slot_of(rig.dictionary, "vehicle_speed")) |
        (1u << slot_of(rig.dictionary, "lateral_g")));
    publish_only(rig.snapshot, rig.dictionary, rig.values, lateral_only, now);
    rig.evaluate(now);
    OBDUCK_CHECK(rig.plan.widgets[0].state == WidgetState::NO_DATA);
    OBDUCK_CHECK(rig.plan.widgets[0].dirty);
    gforce = rig.plan.widgets[0].gforce;
    OBDUCK_CHECK(gforce != nullptr);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(gforce->trail_count()), 0u);
    OBDUCK_CHECK(close_to(gforce->envelope(3), 0.6f));

    rig.interpreter.reset_peaks();
    rig.evaluate(now);
    OBDUCK_CHECK(close_to(rig.plan.widgets[0].gforce->envelope(3), 0.0f));

    // A fresh reading starts the trail again.
    now += 20;
    rig.feed(now);
    rig.evaluate(now);
    OBDUCK_CHECK(rig.plan.widgets[0].state == WidgetState::VALUE);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(rig.plan.widgets[0].gforce->trail_count()), 1u);
}

OBDUCK_TEST(an_xy_trace_bins_along_x_expires_and_keeps_its_reference_run) {
    Rig rig;
    Channel channels[2] = {
        channel_of("engine_rpm", "rpm", DisplayUnit::RPM, 0.0f, 5000.0f),
        channel_of("map_kpa", "kPa", DisplayUnit::KPA, 0.0f, 250.0f),
    };
    ReferencePoint run[3];
    run[0].x = 1000.0f;
    run[0].y = 50.0f;
    run[1].x = 3000.0f;
    run[1].y = 150.0f;
    run[2].x = 5000.0f;
    run[2].y = 200.0f;
    View view;
    OBDUCK_CHECK(view.add(widget_of(WidgetKind::XY), channels, 2, run, 3));
    rig.interpreter.set_view(view);
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("engine_rpm", 1000.0f);
    rig.set("map_kpa", 60.0f);
    rig.feed(0);
    rig.evaluate(0);
    const XyTrace* xy = rig.plan.widgets[0].xy;
    OBDUCK_CHECK(xy != nullptr);
    OBDUCK_CHECK(xy->filled(10));
    OBDUCK_CHECK(close_to(xy->y(10), 60.0f));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(rig.plan.widgets[0].reference_point_count), 3u);
    OBDUCK_CHECK(close_to(rig.plan.widgets[0].reference_points[1].y, 150.0f));

    // The engine moves on to 3000 rpm and stays there: bin 10 is not refreshed again, and is
    // gone 10 s after its last refresh.
    rig.set("engine_rpm", 3000.0f);
    rig.set("map_kpa", 140.0f);
    for (uint32_t now = 100; now <= 10000; now += 100) {
        rig.feed(now);
        rig.evaluate(now);
        if (now < 10000) {
            OBDUCK_CHECK(rig.plan.widgets[0].xy->filled(10));
        }
    }
    xy = rig.plan.widgets[0].xy;
    OBDUCK_CHECK(!xy->filled(10));
    OBDUCK_CHECK(xy->filled(30));
    OBDUCK_CHECK(close_to(xy->y(30), 140.0f));

    // NO_DATA drops the live trace; the reference run is the bundle's and stays.
    rig.feed(10300, group_of(rig.dictionary, "engine_rpm"));
    rig.evaluate(10300);
    OBDUCK_CHECK(rig.plan.widgets[0].state == WidgetState::NO_DATA);
    xy = rig.plan.widgets[0].xy;
    OBDUCK_CHECK(xy != nullptr);
    for (std::size_t bin = 0; bin < XY_BINS; bin++) {
        OBDUCK_CHECK(!xy->filled(bin));
    }
    OBDUCK_CHECK_EQ(static_cast<unsigned>(rig.plan.widgets[0].reference_point_count), 3u);

    // UNAVAILABLE draws no trace at all; the run is still layout data.
    Channel moved[2] = {channels[0], channels[1]};
    copy_text(moved[1].source_unit, sizeof(moved[1].source_unit), "psi");
    View unavailable;
    OBDUCK_CHECK(unavailable.add(widget_of(WidgetKind::XY), moved, 2, run, 3));
    rig.interpreter.set_view(unavailable);
    rig.feed(10400);
    rig.evaluate(10400);
    OBDUCK_CHECK(rig.plan.widgets[0].state == WidgetState::UNAVAILABLE);
    OBDUCK_CHECK(rig.plan.widgets[0].xy == nullptr);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(rig.plan.widgets[0].reference_point_count), 3u);
}

OBDUCK_TEST(every_widget_of_a_full_layout_has_its_own_history) {
    // Eight views of eight strips: 64 histories, reserved with the interpreter, none shared.
    Rig rig;
    View views[MAX_VIEWS_PER_LAYOUT];
    const char* const signals[2] = {"engine_rpm", "vehicle_speed"};
    const char* const units[2] = {"rpm", "kph"};
    for (uint8_t view = 0; view < MAX_VIEWS_PER_LAYOUT; view++) {
        char name[8];
        std::snprintf(name, sizeof(name), "V%u", static_cast<unsigned>(view));
        views[view] = named_view(name);
        for (uint8_t widget = 0; widget < MAX_WIDGETS_PER_VIEW; widget++) {
            const uint8_t which = static_cast<uint8_t>((view + widget) % 2u);
            Channel channel =
                channel_of(signals[which], units[which], DisplayUnit::COUNT, 0.0f, 10000.0f);
            OBDUCK_CHECK(views[view].add(widget_of(WidgetKind::STRIP), &channel, 1));
        }
    }
    OBDUCK_CHECK(rig.interpreter.set_layout(layout_of(views, MAX_VIEWS_PER_LAYOUT)).ok());
    rig.interpreter.set_dictionary(&rig.dictionary);

    rig.set("engine_rpm", 1000.0f);
    rig.set("vehicle_speed", 50.0f);
    rig.feed(0);
    rig.evaluate(0);

    const StripHistory* seen[MAX_VIEWS_PER_LAYOUT * MAX_WIDGETS_PER_VIEW] = {};
    std::size_t count = 0;
    for (uint8_t view = 0; view < MAX_VIEWS_PER_LAYOUT; view++) {
        OBDUCK_CHECK(rig.interpreter.select_view(view));
        rig.evaluate(0);
        for (uint8_t widget = 0; widget < MAX_WIDGETS_PER_VIEW; widget++) {
            const StripHistory* strip = rig.plan.widgets[widget].strip;
            OBDUCK_CHECK(strip != nullptr);
            const float expected = (view + widget) % 2u == 0 ? 1000.0f : 50.0f;
            OBDUCK_CHECK(close_to(strip->sample(STRIP_SAMPLES - 1), expected));
            for (std::size_t other = 0; other < count; other++) {
                OBDUCK_CHECK(seen[other] != strip);
            }
            seen[count++] = strip;
        }
    }
}

namespace {

// For the invariant 2 sweep: eight f32 signals across the three groups, and the lamp's.
const char* const SWEEP_SIGNALS[MAX_CHANNELS_PER_WIDGET] = {
    "engine_rpm",   "vehicle_speed", "coolant_c",                "throttle_pct",
    "intake_air_c", "map_kpa",       "control_module_voltage_v", "lateral_g",
};
const char* const SWEEP_UNITS[MAX_CHANNELS_PER_WIDGET] = {
    "rpm", "kph", "degC", "pct", "degC", "kPa", "V", "g",
};

struct KindCase {
    WidgetKind kind;
    uint8_t channels;
};

const KindCase EVERY_KIND[] = {
    {WidgetKind::DIAL, 1},  {WidgetKind::NUMBER, 1},  {WidgetKind::BAR, 1},
    {WidgetKind::LAMP, 1},  {WidgetKind::DUAL, 2},    {WidgetKind::COLUMNS, 8},
    {WidgetKind::GFORCE, 2}, {WidgetKind::STRIP, 1},  {WidgetKind::XY, 2},
};

const char* signal_for(WidgetKind kind, uint8_t channel) {
    return kind == WidgetKind::LAMP ? "mil_on" : SWEEP_SIGNALS[channel];
}

View sweep_view(const KindCase& entry) {
    Channel channels[MAX_CHANNELS_PER_WIDGET];
    for (uint8_t channel = 0; channel < entry.channels; channel++) {
        if (entry.kind == WidgetKind::LAMP) {
            channels[channel] = lamp_channel("mil_on");
        } else {
            channels[channel] = channel_of(SWEEP_SIGNALS[channel], SWEEP_UNITS[channel],
                                           DisplayUnit::COUNT, 0.0f, 10000.0f);
            channels[channel].has_warn_hi = entry.kind != WidgetKind::GFORCE;
            channels[channel].warn_hi = 50.0f;
        }
    }
    View view;
    ReferencePoint run[2];
    run[1].x = 10000.0f;
    run[1].y = 10000.0f;
    const bool xy = entry.kind == WidgetKind::XY;
    require(view.add(widget_of(entry.kind, WIDGET_FLAG_SHOW_VALUE | WIDGET_FLAG_SHOW_PEAK),
                     channels, entry.channels, xy ? run : nullptr, xy ? 2 : 0),
            "the sweep's widget");
    return view;
}

void fill_sweep_values(Rig& rig) {
    for (uint8_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot++) {
        rig.values[slot] = 100.0f + static_cast<float>(slot);
    }
    rig.set("mil_on", 1.0f);
}

}  // namespace

OBDUCK_TEST(invariant_2_no_stale_channel_of_any_kind_reaches_the_plan_as_a_value) {
    // Every kind, and every channel of it in turn: hold that channel's acquisition group while
    // the others keep arriving. The held channel is NO_DATA with no number, and so is every
    // channel sharing its group; on gforce and xy the whole widget is. Nothing that shows a
    // current reading survives: no strip sample, no trail, no trace bin. Records (a peak) stay.
    for (const KindCase& entry : EVERY_KIND) {
        Rig rig;
        fill_sweep_values(rig);
        rig.interpreter.set_view(sweep_view(entry));
        rig.interpreter.set_dictionary(&rig.dictionary);

        uint32_t now = 0;
        for (uint8_t held = 0; held < entry.channels; held++) {
            rig.feed(now);
            const RenderPlan& fresh = rig.evaluate(now);
            OBDUCK_CHECK(fresh.widgets[0].state == WidgetState::VALUE);
            for (uint8_t channel = 0; channel < entry.channels; channel++) {
                OBDUCK_CHECK(fresh.channel(0, channel)->state == WidgetState::VALUE);
            }

            // Past the polled group's 1500 ms as well as the passive groups' 200 ms.
            now += 1600;
            const uint8_t held_group = group_of(rig.dictionary, signal_for(entry.kind, held));
            rig.feed(now, held_group);
            const RenderPlan& plan = rig.evaluate(now);
            OBDUCK_CHECK(plan.screen == ScreenState::DEGRADED);

            const WidgetRender& widget = plan.widgets[0];
            OBDUCK_CHECK(widget.state == WidgetState::NO_DATA);
            OBDUCK_CHECK(std::isnan(widget.value));
            const bool as_one = entry.kind == WidgetKind::GFORCE || entry.kind == WidgetKind::XY;
            for (uint8_t channel = 0; channel < entry.channels; channel++) {
                const ChannelRender* render = plan.channel(0, channel);
                const bool stale =
                    as_one || group_of(rig.dictionary, signal_for(entry.kind, channel)) ==
                                  held_group;
                if (stale) {
                    if (render->state != WidgetState::NO_DATA || !std::isnan(render->value)) {
                        std::fprintf(stderr, "kind %u held %u channel %u shows %s %f\n",
                                     static_cast<unsigned>(entry.kind),
                                     static_cast<unsigned>(held),
                                     static_cast<unsigned>(channel),
                                     widget_state_name(render->state),
                                     static_cast<double>(render->value));
                    }
                    OBDUCK_CHECK(render->state == WidgetState::NO_DATA);
                    OBDUCK_CHECK(std::isnan(render->value));
                    OBDUCK_CHECK(!render->warning);
                    OBDUCK_CHECK(render->beyond == ScaleEnd::INSIDE);
                } else {
                    OBDUCK_CHECK(render->state == WidgetState::VALUE);
                    OBDUCK_CHECK(!std::isnan(render->value));
                }
            }

            if (entry.kind == WidgetKind::STRIP) {
                OBDUCK_CHECK(widget.strip != nullptr);
                OBDUCK_CHECK(std::isnan(widget.strip->sample(STRIP_SAMPLES - 1)));
                OBDUCK_CHECK(!std::isnan(plan.channel(0, 0)->peak));  // a record stays
            }
            if (entry.kind == WidgetKind::DIAL || entry.kind == WidgetKind::NUMBER) {
                OBDUCK_CHECK(!std::isnan(plan.channel(0, 0)->peak));
            }
            if (entry.kind == WidgetKind::GFORCE) {
                OBDUCK_CHECK(widget.gforce != nullptr);
                OBDUCK_CHECK_EQ(static_cast<unsigned>(widget.gforce->trail_count()), 0u);
            }
            if (entry.kind == WidgetKind::XY) {
                OBDUCK_CHECK(widget.xy != nullptr);
                for (std::size_t bin = 0; bin < XY_BINS; bin++) {
                    OBDUCK_CHECK(!widget.xy->filled(bin));
                }
                OBDUCK_CHECK_EQ(static_cast<unsigned>(widget.reference_point_count), 2u);
            }
            now += 1600;
        }
    }
}

OBDUCK_TEST(invariant_1_no_dictionary_leaves_no_value_peak_or_history_in_the_plan) {
    for (const KindCase& entry : EVERY_KIND) {
        Rig rig;
        fill_sweep_values(rig);
        rig.interpreter.set_view(sweep_view(entry));
        rig.interpreter.set_dictionary(&rig.dictionary);
        rig.feed(0);
        OBDUCK_CHECK(rig.evaluate(0).widgets[0].state == WidgetState::VALUE);

        rig.interpreter.set_dictionary(nullptr);
        rig.feed(50);
        const RenderPlan& plan = rig.evaluate(50);
        OBDUCK_CHECK(plan.screen == ScreenState::DICTIONARY_UPDATING);
        const WidgetRender& widget = plan.widgets[0];
        OBDUCK_CHECK(widget.state == WidgetState::BLOCKED);
        OBDUCK_CHECK(std::isnan(widget.value));
        OBDUCK_CHECK_EQ(std::string(widget.unit), std::string(""));
        OBDUCK_CHECK(widget.strip == nullptr);
        OBDUCK_CHECK(widget.gforce == nullptr);
        OBDUCK_CHECK(widget.xy == nullptr);
        for (uint8_t channel = 0; channel < entry.channels; channel++) {
            const ChannelRender* render = plan.channel(0, channel);
            OBDUCK_CHECK(render->state == WidgetState::BLOCKED);
            OBDUCK_CHECK(std::isnan(render->value));
            OBDUCK_CHECK(std::isnan(render->peak));
            OBDUCK_CHECK(!render->warning);
            OBDUCK_CHECK_EQ(std::string(render->unit), std::string(""));
        }
    }
}
