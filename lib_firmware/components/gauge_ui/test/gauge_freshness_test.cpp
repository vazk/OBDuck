// Invariant 2: stale data is a failure state, not a value, and freshness is per acquisition
// group.
//
// MVP-PLAN.md step 3 names the hard case and rejects the easy one: "verified by holding one
// group stale while other groups keep updating - not by stopping the feed, which is the easy
// case that proves nothing". Every test here keeps frames arriving. Several assert
// explicitly that the frame-level timeout did NOT fire, because a test that let it fire
// would be proving the easy case with extra steps.

#include "gauge_test_support.hpp"

#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/rt_adapter.hpp"
#include "obduck/gauge_ui/sim_source.hpp"
#include "obduck/wire/rt.hpp"
#include "obduck_test.hpp"

#include <cmath>
#include <string>

using obduck::gauge_ui::AGE_MS_SATURATED;
using obduck::gauge_ui::AGE_MS_STALE_UNKNOWN;
using obduck::gauge_ui::IngestStatus;
using obduck::gauge_ui::ingest_status_name;
using obduck::gauge_ui::LayoutInterpreter;
using obduck::gauge_ui::add_widget;
using obduck::gauge_ui::make_widget;
using obduck::gauge_ui::MAX_SLOTS_PER_TOPIC;
using obduck::gauge_ui::RenderPlan;
using obduck::gauge_ui::SampleGroup;
using obduck::gauge_ui::ScreenState;
using obduck::gauge_ui::screen_state_name;
using obduck::gauge_ui::SignalDictionary;
using obduck::gauge_ui::SignalSnapshot;
using obduck::gauge_ui::SimulatedSource;
using obduck::gauge_ui::View;
using obduck::gauge_ui::WidgetKind;
using obduck::gauge_ui::WidgetState;
using obduck::gauge_ui::widget_state_name;
using obduck::gauge_ui_test::committed_canonical_text;
using obduck::gauge_ui_test::load_and_bind;

namespace {

constexpr uint8_t DICT_ID = 11;
constexpr uint8_t TOPIC_ID = 1;

// Group indices in the committed dictionary. Read from the dictionary, never assumed.
uint8_t group_index_of(const SignalDictionary& dictionary, const char* signal_name) {
    const uint8_t slot = dictionary.slot_for_name(signal_name);
    const obduck::gauge_ui::SignalDescriptor* descriptor = dictionary.descriptor_for_slot(slot);
    return descriptor == nullptr ? obduck::gauge_ui::GROUP_INVALID : descriptor->group_index;
}

// The three-widget dash used by the hard case: one widget per acquisition group.
View three_group_view() {
    View view;
    add_widget(view, make_widget("engine_rpm", "rpm", WidgetKind::DIAL, 0.0f, 8000.0f));    // passive_engine
    add_widget(view, make_widget("vehicle_speed", "kph", WidgetKind::NUMBER, 0.0f, 300.0f));  // passive_vehicle
    add_widget(view, make_widget("coolant_c", "degC", WidgetKind::NUMBER, -40.0f, 150.0f));    // polled_obd
    return view;
}

// Runs the simulated source from `from_ms` to `to_ms` in `step_ms` ticks, encoding every
// emitted frame with the real RT encoder and decoding it again before it reaches the
// snapshot. Nothing here takes a shortcut past the wire type, so a freshness test is also
// a test that the age survived the round trip.
void run_feed(SimulatedSource& source, SignalSnapshot& snapshot,
              const SignalDictionary& dictionary, uint32_t from_ms, uint32_t to_ms,
              uint32_t step_ms) {
    for (uint32_t now = from_ms; now <= to_ms; now += step_ms) {
        SampleGroup samples[obduck::gauge_ui::MAX_ACQUISITION_GROUPS];
        const std::size_t count =
            source.sample(now, samples, obduck::gauge_ui::MAX_ACQUISITION_GROUPS);
        if (count == 0) {
            continue;
        }

        obduck::wire::RtGroup groups[obduck::gauge_ui::MAX_ACQUISITION_GROUPS];
        for (std::size_t index = 0; index < count; index++) {
            groups[index] = obduck::gauge_ui::to_rt_group(samples[index]);
        }

        obduck::wire::RtBodyHeader header;
        header.dict_id = DICT_ID;
        header.topic_id = TOPIC_ID;
        header.t_us = static_cast<uint64_t>(now) * 1000u;
        header.group_count = static_cast<uint8_t>(count);

        uint8_t body[256] = {};
        std::size_t body_length = 0;
        const obduck::wire::RtEncodeStatus encoded =
            obduck::wire::encode_rt_body(header, groups, count, body, sizeof(body), body_length);
        OBDUCK_CHECK(encoded == obduck::wire::RtEncodeStatus::OK);

        obduck::wire::RtReader reader;
        OBDUCK_CHECK(reader.parse(body, body_length) == obduck::wire::RtDecodeStatus::OK);

        // A frame arrived, whatever it happened to carry. This is the only thing the
        // frame-level timeout ever learns.
        snapshot.note_frame(now);

        for (std::size_t index = 0; index < reader.group_count(); index++) {
            obduck::wire::RtGroup decoded;
            OBDUCK_CHECK(reader.group_at(index, decoded));
            obduck::gauge_ui::apply_rt_group(snapshot, dictionary, reader.header(), decoded, now);
        }
    }
}

}  // namespace

OBDUCK_TEST(one_group_goes_stale_while_the_other_groups_keep_updating) {
    // THE step-3 hard case.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);

    LayoutInterpreter interpreter;
    interpreter.set_view(three_group_view());
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    run_feed(source, snapshot, dictionary, 0, 1000, 10);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 1000, plan);
    for (std::size_t index = 0; index < plan.widget_count; index++) {
        OBDUCK_CHECK_EQ(std::string(widget_state_name(plan.widgets[index].state)),
                        std::string("VALUE"));
    }

    // Hold the polled group. Frames keep flowing at 50 Hz and simply stop mentioning it -
    // which is the failure a frame-level timeout cannot see, because frames never stop.
    const uint8_t polled = group_index_of(dictionary, "coolant_c");
    source.set_group_enabled(polled, false);

    // coolant_c declares max_age_ms 2000, so run 2.5 s past the hold.
    run_feed(source, snapshot, dictionary, 1010, 3500, 10);

    interpreter.evaluate(snapshot, 3500, plan);

    OBDUCK_CHECK_EQ(std::string(widget_state_name(plan.widgets[0].state)), std::string("VALUE"));
    OBDUCK_CHECK_EQ(std::string(widget_state_name(plan.widgets[1].state)), std::string("VALUE"));
    OBDUCK_CHECK_EQ(std::string(widget_state_name(plan.widgets[2].state)),
                    std::string("NO_DATA"));
    // Never a frozen last reading.
    OBDUCK_CHECK(std::isnan(plan.widgets[2].value));

    // And the frame-level timeout is provably NOT what caught it: frames are arriving.
    OBDUCK_CHECK(snapshot.elapsed_since_frame_ms(3500) < obduck::gauge_ui::DEFAULT_FRAME_TIMEOUT_MS);
    OBDUCK_CHECK(plan.screen != ScreenState::NO_SIGNAL);
    OBDUCK_CHECK_EQ(std::string(screen_state_name(plan.screen)), std::string("DEGRADED"));
}

OBDUCK_TEST(a_held_group_is_still_fresh_before_its_own_max_age_expires) {
    // The other half of the same rule: a group that has been quiet for less than its
    // declared max_age_ms is NOT stale, or the gauge would flicker on every poll cycle.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);

    LayoutInterpreter interpreter;
    interpreter.set_view(three_group_view());
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    run_feed(source, snapshot, dictionary, 0, 1000, 10);
    source.set_group_enabled(group_index_of(dictionary, "coolant_c"), false);
    run_feed(source, snapshot, dictionary, 1010, 2400, 10);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 2400, plan);
    // Last coolant sample was at or before 1000 ms. coolant_c declares 2000, but its group's
    // strictest member, map_kpa, declares 1500, and that is the group's age (D-084).
    OBDUCK_CHECK(plan.widgets[2].state == WidgetState::VALUE);

    interpreter.evaluate(snapshot, 3200, plan);
    OBDUCK_CHECK(plan.widgets[2].state == WidgetState::NO_DATA);
}

OBDUCK_TEST(two_groups_go_stale_at_their_own_declared_ages_not_at_a_shared_one) {
    // passive_engine declares 200 ms and polled_obd declares 2000 ms. A single screen-wide
    // timeout would blank both at the same moment; per-group freshness does not.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);

    LayoutInterpreter interpreter;
    interpreter.set_view(three_group_view());
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    run_feed(source, snapshot, dictionary, 0, 1000, 10);

    // Hold the fast group and the slow group at the same instant.
    source.set_group_enabled(group_index_of(dictionary, "engine_rpm"), false);
    source.set_group_enabled(group_index_of(dictionary, "coolant_c"), false);
    run_feed(source, snapshot, dictionary, 1010, 1400, 10);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 1400, plan);
    // 400 ms after the hold: the 200 ms group is stale, the 2000 ms group is not.
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::NO_DATA);
    OBDUCK_CHECK(plan.widgets[2].state == WidgetState::VALUE);
    // vehicle_speed's own group is still publishing.
    OBDUCK_CHECK(plan.widgets[1].state == WidgetState::VALUE);
}

OBDUCK_TEST(a_group_the_hub_keeps_sending_with_a_growing_age_goes_stale_too) {
    // The second stale case: the group is still IN every frame, but the Hub reports that
    // its samples are old because the PID behind it stopped answering. Nothing stops - not
    // the frames, not the group - and the widget must still blank.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);

    LayoutInterpreter interpreter;
    interpreter.set_view(three_group_view());
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    run_feed(source, snapshot, dictionary, 0, 1000, 10);

    const uint8_t polled = group_index_of(dictionary, "coolant_c");
    source.set_group_age_offset_ms(polled, 2500);  // coolant_c declares max_age_ms 2000
    run_feed(source, snapshot, dictionary, 1010, 2000, 10);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 2000, plan);

    OBDUCK_CHECK(source.group_enabled(polled));
    OBDUCK_CHECK(snapshot.group_state(polled).ever_updated);
    OBDUCK_CHECK(plan.widgets[2].state == WidgetState::NO_DATA);
    OBDUCK_CHECK(std::isnan(plan.widgets[2].value));
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::VALUE);
    OBDUCK_CHECK(plan.screen != ScreenState::NO_SIGNAL);
}

OBDUCK_TEST(the_reported_age_is_advanced_by_locally_elapsed_time) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    values[0] = 1000.0f;
    snapshot.note_frame(1000);
    OBDUCK_CHECK(snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 120, 0x0001u, values,
                                      1000) == IngestStatus::OK);

    const uint8_t engine_group = group_index_of(dictionary, "engine_rpm");
    OBDUCK_CHECK_EQ(static_cast<unsigned>(snapshot.effective_age_ms(engine_group, 1000)), 120u);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(snapshot.effective_age_ms(engine_group, 1050)), 170u);
    // engine_rpm declares max_age_ms 200, so 120 + 90 is stale and 120 + 50 is not.
    OBDUCK_CHECK(!snapshot.group_is_stale(engine_group, 200, 1050));
    OBDUCK_CHECK(snapshot.group_is_stale(engine_group, 200, 1090));
}

OBDUCK_TEST(an_age_that_would_overflow_saturates_below_the_stale_sentinel) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    snapshot.note_frame(0);
    OBDUCK_CHECK(snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 1000, 0x0001u, values, 0) ==
                 IngestStatus::OK);

    const uint8_t engine_group = group_index_of(dictionary, "engine_rpm");
    OBDUCK_CHECK_EQ(static_cast<unsigned>(snapshot.effective_age_ms(engine_group, 600000)),
                    static_cast<unsigned>(AGE_MS_SATURATED));
    // Saturated, not the sentinel: "old" and "the sender said it did not know" stay
    // distinguishable, and both are stale.
    OBDUCK_CHECK(AGE_MS_SATURATED != AGE_MS_STALE_UNKNOWN);
    OBDUCK_CHECK(snapshot.group_is_stale(engine_group, 65534, 600000));
}

OBDUCK_TEST(a_group_reported_with_the_stale_sentinel_is_stale_immediately) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    values[0] = 4000.0f;
    snapshot.note_frame(0);
    OBDUCK_CHECK(snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, AGE_MS_STALE_UNKNOWN,
                                      0x0001u, values, 0) == IngestStatus::OK);

    const uint8_t engine_group = group_index_of(dictionary, "engine_rpm");
    OBDUCK_CHECK(snapshot.group_is_stale(engine_group, 200, 0));

    LayoutInterpreter interpreter;
    interpreter.set_view(three_group_view());
    interpreter.set_dictionary(&dictionary);
    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::NO_DATA);
    OBDUCK_CHECK(std::isnan(plan.widgets[0].value));
}

OBDUCK_TEST(a_group_never_heard_from_is_stale_rather_than_zero) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SignalSnapshot snapshot;
    const uint8_t polled = group_index_of(dictionary, "coolant_c");
    OBDUCK_CHECK(!snapshot.group_state(polled).ever_updated);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(snapshot.effective_age_ms(polled, 0)),
                    static_cast<unsigned>(AGE_MS_STALE_UNKNOWN));
    OBDUCK_CHECK(snapshot.group_is_stale(polled, 2000, 0));
}

OBDUCK_TEST(a_frame_carrying_an_unknown_dict_id_is_dropped_whole) {
    // docs/14-wire-format.md: "a receiver seeing an unknown dict_id refuses to render and
    // re-handshakes". Not "renders what it can".
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    values[0] = 4000.0f;
    snapshot.note_frame(0);
    const IngestStatus status = snapshot.apply_group(
        dictionary, static_cast<uint8_t>(DICT_ID + 1), TOPIC_ID, 0, 0x0001u, values, 0);
    OBDUCK_CHECK_EQ(std::string(ingest_status_name(status)), std::string("UNKNOWN_DICTIONARY"));
    OBDUCK_CHECK(!snapshot.has_value_for_slot(0));
    OBDUCK_CHECK(!snapshot.group_state(0).ever_updated);
}

OBDUCK_TEST(a_frame_for_another_topic_is_dropped_whole) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    values[0] = 4000.0f;
    const IngestStatus status =
        snapshot.apply_group(dictionary, DICT_ID, static_cast<uint8_t>(TOPIC_ID + 1), 0, 0x0001u,
                             values, 0);
    OBDUCK_CHECK(status == IngestStatus::UNKNOWN_DICTIONARY);
    OBDUCK_CHECK(!snapshot.has_value_for_slot(0));
}

OBDUCK_TEST(a_frame_arriving_before_any_dictionary_is_bound_is_dropped_whole) {
    SignalDictionary dictionary;
    OBDUCK_CHECK(obduck::gauge_ui_test::parse_text(dictionary, committed_canonical_text()) ==
                 obduck::gauge_ui::ParseStatus::OK);

    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    values[0] = 4000.0f;
    const IngestStatus status =
        snapshot.apply_group(dictionary, 0, TOPIC_ID, 0, 0x0001u, values, 0);
    OBDUCK_CHECK(status == IngestStatus::NO_RENDERABLE_DICTIONARY);
    OBDUCK_CHECK(!snapshot.has_value_for_slot(0));
}

OBDUCK_TEST(a_group_spanning_two_acquisition_groups_is_refused_and_changes_nothing) {
    // One age cannot describe two acquisition events. Applying it would misalign exactly
    // the way docs/14-wire-format.md says acquisition groups exist to prevent.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    values[0] = 4000.0f;  // engine_rpm, passive_engine
    values[3] = 88.0f;    // coolant_c, polled_obd
    const uint16_t present = static_cast<uint16_t>((1u << 0) | (1u << 3));

    const IngestStatus status =
        snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0, present, values, 0);
    OBDUCK_CHECK_EQ(std::string(ingest_status_name(status)),
                    std::string("MIXED_ACQUISITION_GROUPS"));
    // Nothing half applied.
    OBDUCK_CHECK(!snapshot.has_value_for_slot(0));
    OBDUCK_CHECK(!snapshot.has_value_for_slot(3));
    OBDUCK_CHECK(!snapshot.group_state(0).ever_updated);
    OBDUCK_CHECK(!snapshot.group_state(2).ever_updated);
}

OBDUCK_TEST(a_member_the_hub_stops_sending_is_cleared_while_its_sibling_keeps_updating) {
    // D-063. Freshness is tracked per group and values per slot. Without the clearing rule a
    // member the sender drops keeps its last value under an age its sibling keeps earning,
    // which is invariant 2 failing at the receiver: a frozen coolant reading that looks live.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    const uint8_t coolant = dictionary.slot_for_name("coolant_c");
    const uint8_t intake = dictionary.slot_for_name("intake_air_c");
    OBDUCK_CHECK(coolant != obduck::gauge_ui::SLOT_INVALID);
    OBDUCK_CHECK(intake != obduck::gauge_ui::SLOT_INVALID);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(group_index_of(dictionary, "coolant_c")),
                    static_cast<unsigned>(group_index_of(dictionary, "intake_air_c")));

    View view;
    add_widget(view, make_widget("coolant_c", "degC", WidgetKind::NUMBER, -40.0f, 150.0f));
    add_widget(view, make_widget("intake_air_c", "degC", WidgetKind::NUMBER, -40.0f, 150.0f));
    LayoutInterpreter interpreter;
    interpreter.set_view(view);
    interpreter.set_dictionary(&dictionary);

    // One complete polled group: every active member present, fresh.
    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    uint16_t complete = 0;
    for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot++) {
        const obduck::gauge_ui::SignalDescriptor* descriptor =
            dictionary.descriptor_for_slot(static_cast<uint8_t>(slot));
        if (descriptor != nullptr && descriptor->group_index == group_index_of(dictionary, "coolant_c")) {
            complete = static_cast<uint16_t>(complete | (1u << slot));
            values[slot] = 50.0f + static_cast<float>(slot);
        }
    }
    snapshot.note_frame(0);
    OBDUCK_CHECK(snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0, complete, values, 0) ==
                 IngestStatus::OK);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);
    OBDUCK_CHECK_EQ(std::string(widget_state_name(plan.widgets[0].state)), std::string("VALUE"));
    OBDUCK_CHECK_EQ(std::string(widget_state_name(plan.widgets[1].state)), std::string("VALUE"));

    // The Hub then keeps emitting the group with coolant_c omitted, well inside coolant_c's
    // own max_age_ms, so nothing about age alone can blank it.
    const uint16_t without_coolant = static_cast<uint16_t>(complete & ~(1u << coolant));
    for (uint32_t now = 100; now <= 1000; now += 100) {
        values[intake] = 20.0f + static_cast<float>(now) / 100.0f;
        snapshot.note_frame(now);
        OBDUCK_CHECK(snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0, without_coolant,
                                          values, now) == IngestStatus::OK);
    }

    OBDUCK_CHECK(!snapshot.has_value_for_slot(coolant));
    OBDUCK_CHECK(snapshot.has_value_for_slot(intake));

    interpreter.evaluate(snapshot, 1000, plan);
    OBDUCK_CHECK_EQ(std::string(widget_state_name(plan.widgets[0].state)), std::string("NO_DATA"));
    OBDUCK_CHECK(std::isnan(plan.widgets[0].value));
    OBDUCK_CHECK_EQ(std::string(widget_state_name(plan.widgets[1].state)), std::string("VALUE"));
    // And the frame-level timeout is provably not what did it.
    OBDUCK_CHECK(snapshot.elapsed_since_frame_ms(1000) < obduck::gauge_ui::DEFAULT_FRAME_TIMEOUT_MS);
}

OBDUCK_TEST(a_group_absent_from_a_frame_keeps_its_values_and_keeps_ageing) {
    // D-063's other half: absence is not omission. A group the frame does not mention is left
    // alone, and its age keeps running.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);
    const uint8_t rpm = dictionary.slot_for_name("engine_rpm");
    const uint8_t coolant = dictionary.slot_for_name("coolant_c");

    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    values[coolant] = 90.0f;
    OBDUCK_CHECK(snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0,
                                      static_cast<uint16_t>(1u << coolant), values, 0) ==
                 IngestStatus::OK);
    values[rpm] = 3000.0f;
    OBDUCK_CHECK(snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0,
                                      static_cast<uint16_t>(1u << rpm), values, 500) ==
                 IngestStatus::OK);

    OBDUCK_CHECK(snapshot.has_value_for_slot(coolant));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(snapshot.effective_age_ms(
                        group_index_of(dictionary, "coolant_c"), 500)),
                    500u);
}

OBDUCK_TEST(a_group_carrying_only_slots_this_dictionary_lacks_applies_nothing) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SignalSnapshot snapshot;
    float values[MAX_SLOTS_PER_TOPIC] = {};
    values[12] = 1.0f;
    const IngestStatus status =
        snapshot.apply_group(dictionary, DICT_ID, TOPIC_ID, 0, static_cast<uint16_t>(1u << 12),
                             values, 0);
    OBDUCK_CHECK(status == IngestStatus::NO_KNOWN_SLOTS);
    OBDUCK_CHECK(!snapshot.has_value_for_slot(12));
}

OBDUCK_TEST(no_frame_at_all_is_a_screen_level_state_and_still_blanks_every_widget) {
    // The easy case. Included because it must also work - just not instead of the hard one.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);

    LayoutInterpreter interpreter;
    interpreter.set_view(three_group_view());
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    run_feed(source, snapshot, dictionary, 0, 1000, 10);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 1000, plan);
    OBDUCK_CHECK(plan.screen == ScreenState::OK);

    // Everything stops. 2.5 s later every group is past its own max_age too.
    interpreter.evaluate(snapshot, 3500, plan);
    OBDUCK_CHECK_EQ(std::string(screen_state_name(plan.screen)), std::string("NO_SIGNAL"));
    for (std::size_t index = 0; index < plan.widget_count; index++) {
        OBDUCK_CHECK(plan.widgets[index].state == WidgetState::NO_DATA);
        OBDUCK_CHECK(std::isnan(plan.widgets[index].value));
    }
}

OBDUCK_TEST(a_stale_group_that_starts_updating_again_recovers) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);

    LayoutInterpreter interpreter;
    interpreter.set_view(three_group_view());
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    run_feed(source, snapshot, dictionary, 0, 1000, 10);

    const uint8_t polled = group_index_of(dictionary, "coolant_c");
    source.set_group_enabled(polled, false);
    run_feed(source, snapshot, dictionary, 1010, 3500, 10);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 3500, plan);
    OBDUCK_CHECK(plan.widgets[2].state == WidgetState::NO_DATA);

    source.set_group_enabled(polled, true);
    run_feed(source, snapshot, dictionary, 3510, 4000, 10);
    interpreter.evaluate(snapshot, 4000, plan);
    OBDUCK_CHECK(plan.widgets[2].state == WidgetState::VALUE);
    OBDUCK_CHECK(!std::isnan(plan.widgets[2].value));
}

// --- D-084: a stale group blanks every member together ------------------------------------

OBDUCK_TEST(a_groups_maximum_age_is_the_smallest_its_members_declare) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);
    // polled_obd: coolant 2000, intake air 2000, MAP 1500, voltage 2000, MIL 5000.
    OBDUCK_CHECK_EQ(dictionary.group_max_age_ms(group_index_of(dictionary, "coolant_c")),
                    uint16_t{1500});
    OBDUCK_CHECK_EQ(dictionary.group_max_age_ms(group_index_of(dictionary, "engine_rpm")),
                    uint16_t{200});
    OBDUCK_CHECK_EQ(dictionary.group_max_age_ms(obduck::gauge_ui::GROUP_INVALID), uint16_t{0});
}

OBDUCK_TEST(a_member_with_a_longer_age_blanks_with_its_group_at_the_strictest_members_age) {
    // The half-stale group D-084 closes: MAP (1500) gone while coolant (2000) still showed.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);

    View view;
    add_widget(view, make_widget("coolant_c", "degC", WidgetKind::NUMBER, -40.0f, 150.0f));
    add_widget(view, make_widget("map_kpa", "kPa", WidgetKind::NUMBER, 0.0f, 260.0f));
    add_widget(view, make_widget("mil_on", "bool", WidgetKind::LAMP, 0.0f, 1.0f));
    add_widget(view, make_widget("engine_rpm", "rpm", WidgetKind::DIAL, 0.0f, 8000.0f));
    LayoutInterpreter interpreter;
    interpreter.set_view(view);
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    run_feed(source, snapshot, dictionary, 0, 1000, 10);
    source.set_group_enabled(group_index_of(dictionary, "coolant_c"), false);
    // 1.8 s past the last poll: inside coolant's own 2000 and MIL's 5000, past MAP's 1500.
    run_feed(source, snapshot, dictionary, 1010, 2800, 10);

    RenderPlan plan;
    interpreter.evaluate(snapshot, 2800, plan);
    OBDUCK_CHECK(plan.widgets[0].state == WidgetState::NO_DATA);
    OBDUCK_CHECK(plan.widgets[1].state == WidgetState::NO_DATA);
    OBDUCK_CHECK(plan.widgets[2].state == WidgetState::NO_DATA);
    OBDUCK_CHECK(std::isnan(plan.widgets[0].value));
    OBDUCK_CHECK(std::isnan(plan.widgets[2].value));
    // The other group keeps updating, and frames keep arriving.
    OBDUCK_CHECK(plan.widgets[3].state == WidgetState::VALUE);
    OBDUCK_CHECK(plan.screen != ScreenState::NO_SIGNAL);

    const uint8_t coolant = dictionary.slot_for_name("coolant_c");
    OBDUCK_CHECK(!snapshot.slot_is_fresh(dictionary, coolant, 2800));
    OBDUCK_CHECK(snapshot.has_value_for_slot(coolant));
}

OBDUCK_TEST(a_silent_sender_blanks_every_group_once_the_silence_limit_passes) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);

    SignalSnapshot snapshot;
    snapshot.set_silence_limit_ms(500);
    run_feed(source, snapshot, dictionary, 0, 1000, 10);
    const uint8_t mil = dictionary.slot_for_name("mil_on");
    const uint8_t polled = group_index_of(dictionary, "mil_on");
    OBDUCK_CHECK(snapshot.slot_is_fresh(dictionary, mil, 1000));

    // Nothing arrives. The polled group's own age (1500) has not passed at 1400, but the
    // silence limit has passed by 1501.
    OBDUCK_CHECK(!snapshot.group_is_stale(dictionary, polled, 1400));
    OBDUCK_CHECK(!snapshot.group_is_stale(dictionary, polled, 1500));
    OBDUCK_CHECK(snapshot.group_is_stale(dictionary, polled, 1501));
    OBDUCK_CHECK(!snapshot.slot_is_fresh(dictionary, mil, 1501));

    // Without a limit, the same snapshot ages by the groups alone.
    snapshot.set_silence_limit_ms(0);
    OBDUCK_CHECK(!snapshot.group_is_stale(dictionary, polled, 1501));
}
