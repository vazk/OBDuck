// The simulated signal source: cadence from the dictionary, deterministic waveforms, and
// the round trip through the real RT body.
//
// MVP-PLAN.md puts step 3 before the protocol bench precisely so the display can be brought
// up without a radio, a vehicle, or step 4's RT encoding decision. This is the piece that
// makes that true, and it has to be trustworthy on its own or every test that uses it is
// measuring the fixture.

#include "gauge_test_support.hpp"

#include "obduck/gauge_ui/rt_adapter.hpp"
#include "obduck/gauge_ui/sim_source.hpp"
#include "obduck/wire/rt.hpp"
#include "obduck_test.hpp"

#include <cmath>
#include <string>

using obduck::gauge_ui::MAX_ACQUISITION_GROUPS;
using obduck::gauge_ui::MAX_SLOTS_PER_TOPIC;
using obduck::gauge_ui::SampleGroup;
using obduck::gauge_ui::SignalDictionary;
using obduck::gauge_ui::SignalSnapshot;
using obduck::gauge_ui::SimSlotConfig;
using obduck::gauge_ui::SimulatedSource;
using obduck::gauge_ui::Waveform;
using obduck::gauge_ui_test::committed_canonical_text;
using obduck::gauge_ui_test::load_and_bind;

namespace {

constexpr uint8_t DICT_ID = 5;
constexpr uint8_t TOPIC_ID = 1;

std::size_t count_emissions(SimulatedSource& source, uint8_t group_index, uint32_t from_ms,
                            uint32_t to_ms, uint32_t step_ms) {
    std::size_t emissions = 0;
    for (uint32_t now = from_ms; now <= to_ms; now += step_ms) {
        SampleGroup samples[MAX_ACQUISITION_GROUPS];
        const std::size_t count = source.sample(now, samples, MAX_ACQUISITION_GROUPS);
        for (std::size_t index = 0; index < count; index++) {
            if (samples[index].group_index == group_index) {
                emissions++;
            }
        }
    }
    return emissions;
}

uint8_t group_of(const SignalDictionary& dictionary, const char* signal_name) {
    const obduck::gauge_ui::SignalDescriptor* descriptor =
        dictionary.descriptor_for_slot(dictionary.slot_for_name(signal_name));
    return descriptor == nullptr ? obduck::gauge_ui::GROUP_INVALID : descriptor->group_index;
}

}  // namespace

OBDUCK_TEST(the_source_is_a_pure_function_of_time) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource first;
    SimulatedSource second;
    first.attach(dictionary);
    second.attach(dictionary);

    for (uint32_t now = 0; now < 2000; now += 10) {
        SampleGroup a[MAX_ACQUISITION_GROUPS];
        SampleGroup b[MAX_ACQUISITION_GROUPS];
        const std::size_t count_a = first.sample(now, a, MAX_ACQUISITION_GROUPS);
        const std::size_t count_b = second.sample(now, b, MAX_ACQUISITION_GROUPS);
        OBDUCK_CHECK_EQ(count_a, count_b);
        for (std::size_t index = 0; index < count_a; index++) {
            OBDUCK_CHECK_EQ(static_cast<unsigned>(a[index].present),
                            static_cast<unsigned>(b[index].present));
            for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot++) {
                OBDUCK_CHECK_EQ(a[index].values[slot], b[index].values[slot]);
            }
        }
    }
}

OBDUCK_TEST(each_group_publishes_at_the_rate_the_dictionary_declares) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    // passive_engine 50 Hz, passive_vehicle 20 Hz, polled_obd 5 Hz, sampled every 10 ms for
    // one second. The first emission is at t = 0, hence the + 1.
    SimulatedSource engine_source;
    engine_source.attach(dictionary);
    OBDUCK_CHECK_EQ(count_emissions(engine_source, group_of(dictionary, "engine_rpm"), 0, 1000, 10),
                    static_cast<std::size_t>(51));

    SimulatedSource vehicle_source;
    vehicle_source.attach(dictionary);
    OBDUCK_CHECK_EQ(
        count_emissions(vehicle_source, group_of(dictionary, "vehicle_speed"), 0, 1000, 10),
        static_cast<std::size_t>(21));

    SimulatedSource polled_source;
    polled_source.attach(dictionary);
    OBDUCK_CHECK_EQ(count_emissions(polled_source, group_of(dictionary, "coolant_c"), 0, 1000, 10),
                    static_cast<std::size_t>(6));
}

OBDUCK_TEST(a_disabled_group_stops_being_emitted_while_the_others_continue) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);
    const uint8_t polled = group_of(dictionary, "coolant_c");
    source.set_group_enabled(polled, false);

    std::size_t polled_emissions = 0;
    std::size_t other_emissions = 0;
    for (uint32_t now = 0; now <= 1000; now += 10) {
        SampleGroup samples[MAX_ACQUISITION_GROUPS];
        const std::size_t count = source.sample(now, samples, MAX_ACQUISITION_GROUPS);
        for (std::size_t index = 0; index < count; index++) {
            if (samples[index].group_index == polled) {
                polled_emissions++;
            } else {
                other_emissions++;
            }
        }
    }
    OBDUCK_CHECK_EQ(polled_emissions, static_cast<std::size_t>(0));
    OBDUCK_CHECK(other_emissions > 0);
    OBDUCK_CHECK(!source.group_enabled(polled));
}

OBDUCK_TEST(a_group_carries_exactly_the_slots_the_dictionary_assigns_to_it) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);
    SampleGroup samples[MAX_ACQUISITION_GROUPS];
    const std::size_t count = source.sample(0, samples, MAX_ACQUISITION_GROUPS);
    OBDUCK_CHECK_EQ(count, static_cast<std::size_t>(3));

    for (std::size_t index = 0; index < count; index++) {
        OBDUCK_CHECK(samples[index].present != 0);
        for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot++) {
            const bool carried = (samples[index].present & (1u << slot)) != 0;
            const obduck::gauge_ui::SignalDescriptor* descriptor =
                dictionary.descriptor_for_slot(static_cast<uint8_t>(slot));
            const bool belongs = descriptor != nullptr &&
                                 descriptor->status == obduck::gauge_ui::SignalStatus::ACTIVE &&
                                 descriptor->group_index == samples[index].group_index;
            OBDUCK_CHECK_EQ(carried, belongs);
        }
    }
}

OBDUCK_TEST(a_bool_signal_is_produced_as_zero_or_one) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);
    const uint8_t mil_slot = dictionary.slot_for_name("mil_on");
    OBDUCK_CHECK(mil_slot != obduck::gauge_ui::SLOT_INVALID);

    bool saw_zero = false;
    bool saw_one = false;
    for (uint32_t now = 0; now < 20000; now += 100) {
        const float value = source.value_for_slot(mil_slot, now);
        OBDUCK_CHECK(value == 0.0f || value == 1.0f);
        saw_zero = saw_zero || value == 0.0f;
        saw_one = saw_one || value == 1.0f;
    }
    // The dictionary said the signal is a bool; the simulator was not told twice.
    OBDUCK_CHECK(saw_zero);
    OBDUCK_CHECK(saw_one);
}

OBDUCK_TEST(a_configured_signal_stays_inside_its_declared_range) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);

    SimSlotConfig config;
    config.min = 700.0f;
    config.max = 7200.0f;
    config.period_ms = 9000;
    config.waveform = Waveform::TRIANGLE;
    OBDUCK_CHECK(source.configure_signal("engine_rpm", config));

    const uint8_t slot = dictionary.slot_for_name("engine_rpm");
    float lowest = 1e9f;
    float highest = -1e9f;
    for (uint32_t now = 0; now < 18000; now += 25) {
        const float value = source.value_for_slot(slot, now);
        OBDUCK_CHECK(value >= 700.0f - 0.01f);
        OBDUCK_CHECK(value <= 7200.0f + 0.01f);
        lowest = value < lowest ? value : lowest;
        highest = value > highest ? value : highest;
    }
    OBDUCK_CHECK(lowest < 800.0f);
    OBDUCK_CHECK(highest > 7100.0f);
}

OBDUCK_TEST(configuring_a_signal_the_dictionary_does_not_carry_fails_loudly) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);
    SimSlotConfig config;
    // A demo configured for a signal that is gone must not silently configure nothing.
    OBDUCK_CHECK(!source.configure_signal("oil_pressure_kpa", config));
    OBDUCK_CHECK(source.configure_signal("coolant_c", config));
}

OBDUCK_TEST(a_detached_source_produces_nothing) {
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    OBDUCK_CHECK(!source.is_attached());
    SampleGroup samples[MAX_ACQUISITION_GROUPS];
    OBDUCK_CHECK_EQ(source.sample(0, samples, MAX_ACQUISITION_GROUPS),
                    static_cast<std::size_t>(0));

    source.attach(dictionary);
    OBDUCK_CHECK(source.is_attached());
    OBDUCK_CHECK(source.sample(0, samples, MAX_ACQUISITION_GROUPS) > 0);

    source.detach();
    OBDUCK_CHECK(!source.is_attached());
    OBDUCK_CHECK_EQ(source.sample(1000, samples, MAX_ACQUISITION_GROUPS),
                    static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_simulated_frame_survives_the_real_rt_encoder_and_decoder) {
    // The adapter is the only place gauge_ui knows the RT body exists, and step 4 may still
    // replace that body. This is the test that would fail first if the two ever disagreed
    // about which value is which slot.
    SignalDictionary dictionary;
    load_and_bind(dictionary, committed_canonical_text(), DICT_ID);

    SimulatedSource source;
    source.attach(dictionary);

    SampleGroup samples[MAX_ACQUISITION_GROUPS];
    const std::size_t count = source.sample(500, samples, MAX_ACQUISITION_GROUPS);
    OBDUCK_CHECK_EQ(count, static_cast<std::size_t>(3));

    obduck::wire::RtGroup groups[MAX_ACQUISITION_GROUPS];
    for (std::size_t index = 0; index < count; index++) {
        groups[index] = obduck::gauge_ui::to_rt_group(samples[index]);
    }

    obduck::wire::RtBodyHeader header;
    header.dict_id = DICT_ID;
    header.topic_id = TOPIC_ID;
    header.t_us = 500000;
    header.group_count = static_cast<uint8_t>(count);

    uint8_t body[256] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(obduck::wire::encode_rt_body(header, groups, count, body, sizeof(body),
                                              body_length) ==
                 obduck::wire::RtEncodeStatus::OK);
    OBDUCK_CHECK_EQ(body_length, obduck::wire::rt_body_bytes(groups, count));

    obduck::wire::RtReader reader;
    OBDUCK_CHECK(reader.parse(body, body_length) == obduck::wire::RtDecodeStatus::OK);
    OBDUCK_CHECK_EQ(static_cast<unsigned>(reader.header().dict_id), static_cast<unsigned>(DICT_ID));

    SignalSnapshot snapshot;
    snapshot.note_frame(500);
    for (std::size_t index = 0; index < reader.group_count(); index++) {
        obduck::wire::RtGroup decoded;
        OBDUCK_CHECK(reader.group_at(index, decoded));
        OBDUCK_CHECK(obduck::gauge_ui::apply_rt_group(snapshot, dictionary, reader.header(),
                                                      decoded, 500) ==
                     obduck::gauge_ui::IngestStatus::OK);
    }

    // Every active slot arrived, and arrived as the value the source produced.
    for (std::size_t slot = 0; slot < dictionary.signal_count(); slot++) {
        const uint8_t slot_index = static_cast<uint8_t>(slot);
        OBDUCK_CHECK(snapshot.has_value_for_slot(slot_index));
        OBDUCK_CHECK_EQ(snapshot.value_for_slot(slot_index),
                        source.value_for_slot(slot_index, 500));
    }
}

OBDUCK_TEST(a_hold_window_opens_for_the_end_of_each_period_only) {
    using obduck::gauge_ui::hold_window_active;

    // 30 s period, last 10 s held: published 0..19999, held 20000..29999, then round again.
    OBDUCK_CHECK(!hold_window_active(0, 30000, 10000));
    OBDUCK_CHECK(!hold_window_active(19999, 30000, 10000));
    OBDUCK_CHECK(hold_window_active(20000, 30000, 10000));
    OBDUCK_CHECK(hold_window_active(29999, 30000, 10000));
    OBDUCK_CHECK(!hold_window_active(30000, 30000, 10000));
    OBDUCK_CHECK(hold_window_active(50000, 30000, 10000));
}

OBDUCK_TEST(a_hold_window_with_no_period_or_no_hold_never_opens) {
    using obduck::gauge_ui::hold_window_active;

    OBDUCK_CHECK(!hold_window_active(5000, 0, 10000));
    OBDUCK_CHECK(!hold_window_active(5000, 30000, 0));
}

OBDUCK_TEST(a_hold_window_as_long_as_its_period_is_always_open) {
    using obduck::gauge_ui::hold_window_active;

    OBDUCK_CHECK(hold_window_active(0, 10000, 10000));
    OBDUCK_CHECK(hold_window_active(123456, 10000, 20000));
}
