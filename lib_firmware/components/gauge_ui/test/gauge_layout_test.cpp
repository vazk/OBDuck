// The layout interpreter: invariant 8 (resolve by name, never by slot) and invariant 1
// (never render data you cannot prove you understand).
//
// MVP-PLAN.md step 3's exit criterion for invariant 8 is specific: "proven by rendering a
// layout that names a signal added after the firmware was built". The first test below does
// exactly that, and proves the "after the firmware was built" half against the generated
// header this binary was compiled with rather than asserting it in a comment.

#include "build_time_dictionary.hpp"
#include "gauge_test_support.hpp"

#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck_test.hpp"

#include <cmath>
#include <cstring>
#include <string>

using obduck::gauge_ui::LayoutInterpreter;
using obduck::gauge_ui::make_widget;
using obduck::gauge_ui::RenderPlan;
using obduck::gauge_ui::ScreenState;
using obduck::gauge_ui::screen_state_name;
using obduck::gauge_ui::SignalDictionary;
using obduck::gauge_ui::SignalSnapshot;
using obduck::gauge_ui::View;
using obduck::gauge_ui::Widget;
using obduck::gauge_ui::WidgetKind;
using obduck::gauge_ui::WidgetState;
using obduck::gauge_ui::widget_state_name;
using obduck::gauge_ui_test::build_time_dictionary_contains;
using obduck::gauge_ui_test::build_time_dictionary_sha256_hex;
using obduck::gauge_ui_test::canonical_text_with_appended_signal;
using obduck::gauge_ui_test::committed_canonical_text;
using obduck::gauge_ui_test::load_and_bind;
using obduck::gauge_ui_test::canonical_text_with_slot_retired;
using obduck::gauge_ui_test::with_replacement;

namespace {

constexpr uint8_t DICT_ID = 7;
constexpr uint8_t TOPIC_ID = 1;

// Applies one value to one slot, as one acquisition group's worth of samples.
void publish(SignalSnapshot& snapshot, const SignalDictionary& dictionary, uint8_t slot,
             float value, uint32_t now_ms) {
    float values[obduck::gauge_ui::MAX_SLOTS_PER_TOPIC] = {};
    values[slot] = value;
    snapshot.note_frame(now_ms);
    const obduck::gauge_ui::IngestStatus status =
        snapshot.apply_group(dictionary, dictionary.dict_id(), TOPIC_ID, 0,
                             static_cast<uint16_t>(1u << slot), values, now_ms);
    OBDUCK_CHECK(status == obduck::gauge_ui::IngestStatus::OK);
}

View one_widget_view(const char* signal_name, const char* expect_unit) {
    View view;
    Widget widget = make_widget(signal_name, WidgetKind::DIAL, 0.0f, 1000.0f);
    if (expect_unit != nullptr) {
        std::memcpy(widget.expect_unit, expect_unit, std::strlen(expect_unit) + 1);
    }
    view.add(widget);
    return view;
}

// The extra signal every "added after the build" test uses. Appended as slot 8, leaving
// slots 0..7 exactly where they were, which is what adding a signal to signals.yaml does
// under invariant 7.
std::string dictionary_with_a_signal_added_after_the_build() {
    return canonical_text_with_appended_signal(committed_canonical_text(), "008",
                                               "oil_pressure_kpa", "kPa", "polled_obd", "2000");
}

}  // namespace

OBDUCK_TEST(a_layout_renders_a_signal_that_did_not_exist_when_the_firmware_was_built) {
    // 1. The name really is absent from the dictionary this binary was compiled against.
    //    If somebody adds oil_pressure_kpa to schema/signals.yaml, this line fails and the
    //    test stops being a proof - which is the correct outcome, not an inconvenience.
    OBDUCK_CHECK(!build_time_dictionary_contains("oil_pressure_kpa"));
    OBDUCK_CHECK(build_time_dictionary_contains("engine_rpm"));

    // 2. A layout that names it. There is no slot index anywhere in a Widget to fill in.
    View view;
    view.add(make_widget("engine_rpm", WidgetKind::DIAL, 0.0f, 8000.0f));
    view.add(make_widget("oil_pressure_kpa", WidgetKind::NUMBER, 0.0f, 1000.0f));

    LayoutInterpreter interpreter;
    interpreter.set_view(view);

    // 3. Against the dictionary the firmware was built with, the new widget is unavailable
    //    and the rest of the view still works.
    SignalDictionary built;
    load_and_bind(built, committed_canonical_text(), DICT_ID);
    OBDUCK_CHECK_EQ(obduck::vectors::hex_from_bytes(built.identity().data(), 32),
                    std::string(build_time_dictionary_sha256_hex()));

    interpreter.set_dictionary(&built);
    SignalSnapshot snapshot;
    publish(snapshot, built, built.slot_for_name("engine_rpm"), 3200.0f, 1000);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 1000, plan);
    OBDUCK_CHECK_EQ(std::string(widget_state_name(plan.widgets[0].state)), std::string("VALUE"));
    OBDUCK_CHECK_EQ(std::string(widget_state_name(plan.widgets[1].state)),
                    std::string("UNAVAILABLE"));
    OBDUCK_CHECK_EQ(std::string(screen_state_name(plan.screen)), std::string("DEGRADED"));

    // 4. Now the signal is added. Same firmware, same layout, new dictionary - the only
    //    thing that changed is data that arrived over `ctl`.
    SignalDictionary extended;
    load_and_bind(extended, dictionary_with_a_signal_added_after_the_build(), DICT_ID);
    OBDUCK_CHECK(obduck::vectors::hex_from_bytes(extended.identity().data(), 32) !=
                 std::string(build_time_dictionary_sha256_hex()));

    interpreter.set_dictionary(&extended);
    SignalSnapshot extended_snapshot;
    const uint8_t rpm_slot = extended.slot_for_name("engine_rpm");
    const uint8_t oil_slot = extended.slot_for_name("oil_pressure_kpa");
    OBDUCK_CHECK_EQ(static_cast<unsigned>(rpm_slot), 0u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(oil_slot), 8u);

    publish(extended_snapshot, extended, rpm_slot, 3200.0f, 1000);
    publish(extended_snapshot, extended, oil_slot, 412.5f, 1000);

    interpreter.evaluate(extended_snapshot, 1000, plan);
    OBDUCK_CHECK_EQ(std::string(widget_state_name(plan.widgets[1].state)), std::string("VALUE"));
    OBDUCK_CHECK_EQ(plan.widgets[1].value, 412.5f);
    // The unit came from the dictionary, which is the only place it can have come from:
    // nothing in this binary was compiled knowing that oil_pressure_kpa is in kPa.
    OBDUCK_CHECK_EQ(std::string(plan.widgets[1].unit), std::string("kPa"));
    OBDUCK_CHECK_EQ(std::string(screen_state_name(plan.screen)), std::string("OK"));
}

OBDUCK_TEST(the_same_layout_follows_a_signal_that_moved_to_a_different_slot) {
    // Two dictionaries that carry the same name at different indices. A layout holding a
    // slot index would render the wrong signal here; one holding a name cannot.
    const std::string original = committed_canonical_text();
    const std::string appended = canonical_text_with_appended_signal(
        original, "008", "oil_pressure_kpa", "kPa", "polled_obd", "2000");
    const std::string appended_later = canonical_text_with_appended_signal(
        canonical_text_with_appended_signal(original, "008", "filler_a", "kPa", "polled_obd",
                                            "2000"),
        "009", "oil_pressure_kpa", "kPa", "polled_obd", "2000");

    SignalDictionary first;
    load_and_bind(first, appended, DICT_ID);
    SignalDictionary second;
    load_and_bind(second, appended_later, DICT_ID);

    OBDUCK_CHECK_EQ(static_cast<unsigned>(first.slot_for_name("oil_pressure_kpa")), 8u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(second.slot_for_name("oil_pressure_kpa")), 9u);

    LayoutInterpreter interpreter;
    interpreter.set_view(one_widget_view("oil_pressure_kpa", "kPa"));

    for (const SignalDictionary* dictionary : {&first, &second}) {
        interpreter.set_dictionary(dictionary);
        SignalSnapshot snapshot;
        publish(snapshot, *dictionary, dictionary->slot_for_name("oil_pressure_kpa"), 250.0f,
                500);
        RenderPlan plan;
        interpreter.evaluate(snapshot, 500, plan);
        OBDUCK_CHECK(plan.widgets[0].state == WidgetState::VALUE);
        OBDUCK_CHECK_EQ(plan.widgets[0].value, 250.0f);
    }
}

OBDUCK_TEST(an_unknown_dictionary_renders_nothing_at_all) {
    // Invariant 1. Not a last value, not a zero, not a unit - nothing.
    View view;
    view.add(make_widget("engine_rpm", WidgetKind::DIAL, 0.0f, 8000.0f));
    view.add(make_widget("coolant_c", WidgetKind::NUMBER, 0.0f, 150.0f));

    LayoutInterpreter interpreter;
    interpreter.set_view(view);
    interpreter.set_dictionary(nullptr);

    SignalSnapshot snapshot;
    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);

    OBDUCK_CHECK_EQ(std::string(screen_state_name(plan.screen)),
                    std::string("DICTIONARY_UPDATING"));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(plan.widget_count), 2u);
    for (std::size_t index = 0; index < plan.widget_count; index++) {
        OBDUCK_CHECK(plan.widgets[index].state == WidgetState::BLOCKED);
        OBDUCK_CHECK(std::isnan(plan.widgets[index].value));
        OBDUCK_CHECK_EQ(std::string(plan.widgets[index].unit), std::string(""));
    }
    OBDUCK_CHECK_EQ(interpreter.resolved_widget_count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_parsed_but_unbound_dictionary_renders_nothing) {
    // The dangerous case: a perfectly well formed dictionary that nobody authenticated.
    SignalDictionary dictionary;
    OBDUCK_CHECK(obduck::gauge_ui_test::parse_text(dictionary, committed_canonical_text()) ==
                 obduck::gauge_ui::ParseStatus::OK);
    OBDUCK_CHECK(dictionary.is_parsed());
    OBDUCK_CHECK(!dictionary.is_renderable());

    LayoutInterpreter interpreter;
    interpreter.set_view(one_widget_view("engine_rpm", nullptr));
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);
    OBDUCK_CHECK(plan.screen == ScreenState::DICTIONARY_UPDATING);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::BLOCKED);
    OBDUCK_CHECK(std::isnan(plan.widgets[0].value));
}

OBDUCK_TEST(values_already_on_screen_are_dropped_when_the_dictionary_becomes_unknown) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    LayoutInterpreter interpreter;
    interpreter.set_view(one_widget_view("engine_rpm", nullptr));
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    publish(snapshot, dictionary, 0, 4500.0f, 100);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 100, plan);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::VALUE);
    OBDUCK_CHECK_EQ(plan.widgets[0].value, 4500.0f);

    // A dictionary change arrives and the new one is not the bound one.
    interpreter.set_dictionary(nullptr);
    interpreter.evaluate(snapshot, 120, plan);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::BLOCKED);
    OBDUCK_CHECK(std::isnan(plan.widgets[0].value));
}

OBDUCK_TEST(waiting_for_vehicle_and_incompatible_are_distinct_blocking_states) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    LayoutInterpreter interpreter;
    interpreter.set_view(one_widget_view("engine_rpm", "rpm"));
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);
    OBDUCK_CHECK(plan.screen == ScreenState::WAITING_FOR_VEHICLE);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::NO_DATA);

    interpreter.set_incompatible(true);
    interpreter.evaluate(snapshot, 0, plan);
    OBDUCK_CHECK(plan.screen == ScreenState::INCOMPATIBLE);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::BLOCKED);
    OBDUCK_CHECK(std::isnan(plan.widgets[0].value));

    interpreter.set_incompatible(false);
    interpreter.evaluate(snapshot, 0, plan);
    OBDUCK_CHECK(plan.screen == ScreenState::WAITING_FOR_VEHICLE);
}

OBDUCK_TEST(a_widget_drawn_for_one_unit_refuses_a_signal_in_another) {
    // "A gauge showing the wrong units is worse than a blank one." The dictionary carries
    // map_kpa in kPa; a widget built for psi must not simply print the number.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    LayoutInterpreter interpreter;
    interpreter.set_view(one_widget_view("map_kpa", "psi"));
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    publish(snapshot, dictionary, dictionary.slot_for_name("map_kpa"), 180.0f, 10);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 10, plan);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::UNAVAILABLE);
    OBDUCK_CHECK(std::isnan(plan.widgets[0].value));

    // The same widget with the unit it was actually drawn for renders.
    interpreter.set_view(one_widget_view("map_kpa", "kPa"));
    interpreter.evaluate(snapshot, 10, plan);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::VALUE);
    OBDUCK_CHECK_EQ(plan.widgets[0].value, 180.0f);
}

OBDUCK_TEST(a_widget_naming_a_retired_signal_is_unavailable_not_a_value) {
    // A real tombstone, shaped as the generator emits it (D-062), not a status flip.
    const std::string retired = canonical_text_with_slot_retired(committed_canonical_text(), "004");
    SignalDictionary dictionary;
    load_and_bind(dictionary, retired, DICT_ID);

    LayoutInterpreter interpreter;
    View view;
    view.add(make_widget("intake_air_c", WidgetKind::NUMBER, -40.0f, 120.0f));
    view.add(make_widget("coolant_c", WidgetKind::NUMBER, -40.0f, 150.0f));
    interpreter.set_view(view);
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    publish(snapshot, dictionary, dictionary.slot_for_name("coolant_c"), 88.0f, 10);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 10, plan);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::UNAVAILABLE);
    OBDUCK_CHECK(plan.widgets[1].state == WidgetState::VALUE);
}

OBDUCK_TEST(one_unresolved_widget_does_not_stop_the_rest_of_the_view) {
    // docs/09-versioning.md: degrade per widget, not per screen.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    View view;
    view.add(make_widget("engine_rpm", WidgetKind::DIAL, 0.0f, 8000.0f));
    view.add(make_widget("a_signal_this_dictionary_never_had", WidgetKind::NUMBER, 0.0f, 1.0f));
    view.add(make_widget("throttle_pct", WidgetKind::BAR, 0.0f, 100.0f));

    LayoutInterpreter interpreter;
    interpreter.set_view(view);
    interpreter.set_dictionary(&dictionary);
    OBDUCK_CHECK_EQ(interpreter.resolved_widget_count(), static_cast<std::size_t>(2));

    SignalSnapshot snapshot;
    float values[obduck::gauge_ui::MAX_SLOTS_PER_TOPIC] = {};
    values[0] = 2500.0f;
    values[2] = 17.5f;
    snapshot.note_frame(50);
    OBDUCK_CHECK(snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0, 0x0005u, values, 50) ==
                 obduck::gauge_ui::IngestStatus::OK);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 50, plan);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::VALUE);
    OBDUCK_CHECK(plan.widgets[1].state == WidgetState::UNAVAILABLE);
    OBDUCK_CHECK(plan.widgets[2].state == WidgetState::VALUE);
    OBDUCK_CHECK_EQ(plan.widgets[2].value, 17.5f);
    OBDUCK_CHECK(plan.screen == ScreenState::DEGRADED);
}

OBDUCK_TEST(a_signal_that_resolved_but_never_arrived_is_no_data_not_zero) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    LayoutInterpreter interpreter;
    interpreter.set_view(one_widget_view("coolant_c", nullptr));
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    snapshot.note_frame(0);
    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::NO_DATA);
    OBDUCK_CHECK(std::isnan(plan.widgets[0].value));
}

OBDUCK_TEST(a_nan_value_for_a_present_slot_is_no_data) {
    // docs/14-wire-format.md: NaN is the "no value" sentinel for a present slot whose
    // acquisition failed, and the codec carries it through unchanged. A gauge must not
    // draw a needle from it.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    LayoutInterpreter interpreter;
    interpreter.set_view(one_widget_view("engine_rpm", nullptr));
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    publish(snapshot, dictionary, 0, NAN, 10);
    RenderPlan plan;
    interpreter.evaluate(snapshot, 10, plan);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::NO_DATA);
    OBDUCK_CHECK(std::isnan(plan.widgets[0].value));
}

OBDUCK_TEST(the_first_plan_is_entirely_dirty_and_an_unchanged_one_is_not) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    View view;
    view.add(make_widget("engine_rpm", WidgetKind::DIAL, 0.0f, 8000.0f));
    view.add(make_widget("throttle_pct", WidgetKind::BAR, 0.0f, 100.0f));

    LayoutInterpreter interpreter;
    interpreter.set_view(view);
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    float values[obduck::gauge_ui::MAX_SLOTS_PER_TOPIC] = {};
    values[0] = 1000.0f;
    values[2] = 10.0f;
    snapshot.note_frame(0);
    snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0, 0x0005u, values, 0);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);
    OBDUCK_CHECK_EQ(plan.dirty_count(), static_cast<std::size_t>(2));

    snapshot.note_frame(20);
    snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0, 0x0005u, values, 20);
    interpreter.evaluate(snapshot, 20, plan);
    OBDUCK_CHECK_EQ(plan.dirty_count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(only_the_widget_that_moved_is_dirty) {
    // This is what makes "small dirty regions" a property the device layer can act on:
    // a needle sweep repaints one widget, not 217,000 pixels.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    View view;
    view.add(make_widget("engine_rpm", WidgetKind::DIAL, 0.0f, 8000.0f));
    view.add(make_widget("throttle_pct", WidgetKind::BAR, 0.0f, 100.0f));

    LayoutInterpreter interpreter;
    interpreter.set_view(view);
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    float values[obduck::gauge_ui::MAX_SLOTS_PER_TOPIC] = {};
    values[0] = 1000.0f;
    values[2] = 10.0f;
    snapshot.note_frame(0);
    snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0, 0x0005u, values, 0);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);

    values[0] = 1200.0f;
    snapshot.note_frame(20);
    snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0, 0x0005u, values, 20);
    interpreter.evaluate(snapshot, 20, plan);

    OBDUCK_CHECK_EQ(plan.dirty_count(), static_cast<std::size_t>(1));
    OBDUCK_CHECK(plan.widgets[0].dirty);
    OBDUCK_CHECK(!plan.widgets[1].dirty);
}

OBDUCK_TEST(a_change_smaller_than_the_declared_dirty_epsilon_does_not_repaint) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    View view;
    Widget widget = make_widget("engine_rpm", WidgetKind::DIAL, 0.0f, 8000.0f);
    widget.dirty_epsilon = 25.0f;
    view.add(widget);

    LayoutInterpreter interpreter;
    interpreter.set_view(view);
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    publish(snapshot, dictionary, 0, 3000.0f, 0);
    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);

    publish(snapshot, dictionary, 0, 3010.0f, 20);
    interpreter.evaluate(snapshot, 20, plan);
    OBDUCK_CHECK(!plan.widgets[0].dirty);
    // The plan still carries the true value; only the repaint was skipped.
    OBDUCK_CHECK_EQ(plan.widgets[0].value, 3010.0f);

    publish(snapshot, dictionary, 0, 3040.0f, 40);
    interpreter.evaluate(snapshot, 40, plan);
    OBDUCK_CHECK(plan.widgets[0].dirty);
}

OBDUCK_TEST(sub_epsilon_steps_accumulate_against_the_last_painted_value) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    View view;
    Widget widget = make_widget("engine_rpm", WidgetKind::DIAL, 0.0f, 8000.0f);
    widget.dirty_epsilon = 25.0f;
    view.add(widget);

    LayoutInterpreter interpreter;
    interpreter.set_view(view);
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    RenderPlan plan;
    publish(snapshot, dictionary, 0, 3000.0f, 0);
    interpreter.evaluate(snapshot, 0, plan);
    OBDUCK_CHECK(plan.widgets[0].dirty);

    std::size_t repaint_count = 0;
    float last_painted_value = 3000.0f;
    for (uint32_t step = 1; step <= 10; step++) {
        const float value = 3000.0f + static_cast<float>(step * 10);
        publish(snapshot, dictionary, 0, value, step * 20);
        interpreter.evaluate(snapshot, step * 20, plan);
        if (plan.widgets[0].dirty) {
            repaint_count++;
            last_painted_value = plan.widgets[0].value;
        }
        OBDUCK_CHECK(std::fabs(value - last_painted_value) < widget.dirty_epsilon);
    }

    OBDUCK_CHECK_EQ(repaint_count, static_cast<std::size_t>(3));
}

OBDUCK_TEST(a_burn_in_shift_makes_the_whole_view_dirty) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    View view;
    view.add(make_widget("engine_rpm", WidgetKind::DIAL, 0.0f, 8000.0f));
    view.add(make_widget("throttle_pct", WidgetKind::BAR, 0.0f, 100.0f));

    LayoutInterpreter interpreter;
    interpreter.set_view(view);
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    float values[obduck::gauge_ui::MAX_SLOTS_PER_TOPIC] = {};
    values[0] = 1000.0f;
    values[2] = 10.0f;
    snapshot.note_frame(0);
    snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0, 0x0005u, values, 0);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);
    snapshot.note_frame(20);
    snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0, 0x0005u, values, 20);
    interpreter.evaluate(snapshot, 20, plan);
    OBDUCK_CHECK_EQ(plan.dirty_count(), static_cast<std::size_t>(0));

    interpreter.set_pixel_shift(2, -2);
    interpreter.evaluate(snapshot, 40, plan);
    OBDUCK_CHECK_EQ(plan.dirty_count(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(static_cast<int>(plan.shift_x), 2);
    OBDUCK_CHECK_EQ(static_cast<int>(plan.shift_y), -2);
}

OBDUCK_TEST(a_view_refuses_more_widgets_than_this_build_can_hold) {
    View view;
    for (std::size_t index = 0; index < obduck::gauge_ui::MAX_WIDGETS_PER_VIEW; index++) {
        OBDUCK_CHECK(view.add(make_widget("engine_rpm", WidgetKind::NUMBER, 0.0f, 1.0f)));
    }
    // Refused rather than silently clipped: a bundle that half installed is worse than one
    // that was rejected (invariant 14).
    OBDUCK_CHECK(!view.add(make_widget("engine_rpm", WidgetKind::NUMBER, 0.0f, 1.0f)));
    OBDUCK_CHECK_EQ(static_cast<std::size_t>(view.widget_count),
                    obduck::gauge_ui::MAX_WIDGETS_PER_VIEW);
}
