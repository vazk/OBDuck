// The Hub's RT plan, read from the committed dictionary by the real canonical parser.

#include "obduck/product_stack/topic_plan.hpp"

#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

using obduck::product_stack::PlanStatus;
using obduck::product_stack::plan_status_name;
using obduck::product_stack::topic_plan_from_dictionary;
using obduck::rt_publisher::TopicPlan;

namespace {

std::string committed_dictionary() {
    const std::string path =
        std::string(obduck::vectors::testvectors_directory()) + "/../generated/sigdict_canonical_v1.txt";
    std::ifstream file(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

std::string replaced(std::string text, const std::string& from, const std::string& to) {
    const std::size_t at = text.find(from);
    if (at != std::string::npos) {
        text.replace(at, from.size(), to);
    }
    return text;
}

PlanStatus plan_of(const std::string& text, TopicPlan& plan) {
    return topic_plan_from_dictionary(reinterpret_cast<const uint8_t*>(text.data()), text.size(), plan);
}

std::string slot_key(unsigned slot, const char* field) {
    char key[24];
    std::snprintf(key, sizeof(key), "slot.%03u.%s=", slot, field);
    return key;
}

// The value of `slot.NNN.<field>=` in the canonical text, or "" when the slot has none.
std::string declared(const std::string& text, unsigned slot, const char* field) {
    const std::string key = slot_key(slot, field);
    const std::size_t at = text.find(key);
    if (at == std::string::npos) {
        return std::string();
    }
    const std::size_t begin = at + key.size();
    return text.substr(begin, text.find('\n', begin) - begin);
}

// The slot the canonical text gives this signal name, found by name (invariant 8).
unsigned slot_named(const std::string& text, const std::string& name) {
    for (unsigned slot = 0; slot < 16; slot = slot + 1) {
        if (declared(text, slot, "name") == name) {
            return slot;
        }
    }
    return 16;
}

// The lowest and highest value a slot takes over a minute of the simulated source.
void span_of(const obduck::rt_publisher::SimulatedTopic& source, unsigned slot, float& low,
             float& high) {
    low = INFINITY;
    high = -INFINITY;
    for (uint64_t now = 0; now < 60000; now = now + 7) {
        const float value = source.value_for_slot(static_cast<uint8_t>(slot), now);
        low = value < low ? value : low;
        high = value > high ? value : high;
    }
}

}  // namespace

OBDUCK_TEST(the_committed_dictionary_gives_one_group_per_declared_group) {
    const std::string text = committed_dictionary();
    OBDUCK_CHECK(!text.empty());
    TopicPlan plan;
    OBDUCK_CHECK_EQ(std::string(plan_status_name(plan_of(text, plan))), std::string("OK"));

    // Groups in declaration order: passive_engine (50 Hz: slots 0 and 2), passive_vehicle
    // (20 Hz: slot 1), polled_obd (5 Hz: slots 3 to 7). Read from the dictionary, not assumed
    // by the publisher.
    OBDUCK_CHECK_EQ(plan.topic_id, uint8_t{1});
    OBDUCK_CHECK_EQ(plan.dict_id, obduck::rt_publisher::MVP_DICT_ID);
    OBDUCK_CHECK_EQ(plan.group_count, std::size_t{3});
    OBDUCK_CHECK_EQ(plan.groups[0].members, uint16_t{0x0005});
    OBDUCK_CHECK_EQ(plan.groups[0].period_ms, 20u);
    OBDUCK_CHECK_EQ(plan.groups[1].members, uint16_t{0x0002});
    OBDUCK_CHECK_EQ(plan.groups[1].period_ms, 50u);
    OBDUCK_CHECK_EQ(plan.groups[2].members, uint16_t{0x00F8});
    OBDUCK_CHECK_EQ(plan.groups[2].period_ms, 200u);
    OBDUCK_CHECK_EQ(plan.boolean_slots, uint16_t{0x0080});
    OBDUCK_CHECK(obduck::rt_publisher::plan_is_valid(plan));
}

OBDUCK_TEST(each_active_slot_in_the_plan_carries_the_unit_the_dictionary_declares) {
    const std::string text = committed_dictionary();
    TopicPlan plan;
    OBDUCK_CHECK(plan_of(text, plan) == PlanStatus::OK);
    std::size_t declared_units = 0;
    for (unsigned slot = 0; slot < 16; slot = slot + 1) {
        const std::string unit = declared(text, slot, "unit");
        OBDUCK_CHECK_EQ(std::string(plan.units[slot]), unit);
        declared_units = declared_units + (unit.empty() ? 0 : 1);
    }
    OBDUCK_CHECK_EQ(declared_units, std::size_t{8});
}

OBDUCK_TEST(the_committed_dictionary_simulates_engine_speed_to_8000_rpm_and_voltage_within_11_to_15_v) {
    // MVP's Hub publishes this simulation until WP5 replaces it with the vehicle's signals.
    // Before units reached the plan, every signal swept 0..100: RPM never passed 100 and the
    // voltage reached 99 V.
    const std::string text = committed_dictionary();
    TopicPlan plan;
    OBDUCK_CHECK(plan_of(text, plan) == PlanStatus::OK);
    obduck::rt_publisher::SimulatedTopic source;
    OBDUCK_CHECK(source.attach(plan));

    const unsigned rpm = slot_named(text, "engine_rpm");
    const unsigned voltage = slot_named(text, "control_module_voltage_v");
    OBDUCK_CHECK(rpm < 16 && voltage < 16);
    float low = 0.0f;
    float high = 0.0f;
    span_of(source, rpm, low, high);
    OBDUCK_CHECK(low >= 0.0f && low < 100.0f);
    OBDUCK_CHECK(high > 7900.0f && high <= 8000.0f);
    span_of(source, voltage, low, high);
    OBDUCK_CHECK(low >= 11.0f && low < 11.1f);
    OBDUCK_CHECK(high > 14.9f && high <= 15.0f);
}

OBDUCK_TEST(text_that_is_not_a_canonical_dictionary_gives_no_plan) {
    TopicPlan plan;
    OBDUCK_CHECK_EQ(std::string(plan_status_name(plan_of("not a dictionary\n", plan))),
                    std::string("NOT_CANONICAL"));
    OBDUCK_CHECK_EQ(std::string(plan_status_name(plan_of("", plan))), std::string("NOT_CANONICAL"));
}

OBDUCK_TEST(a_retired_slot_is_never_published) {
    // Retiring slot 1, the only member of passive_vehicle, leaves that group with nothing to
    // publish, so the plan has two groups and slot 1 is in neither.
    std::string text = committed_dictionary();
    const std::size_t begin = text.find("slot.001.status=active\n");
    const std::size_t end = text.find("slot.002.status=");
    OBDUCK_CHECK(begin != std::string::npos && end != std::string::npos);
    text.replace(begin, end - begin,
                 "slot.001.status=retired\nslot.001.name=vehicle_speed\nslot.001.unit=kph\nslot.001.type=f32\n");
    TopicPlan plan;
    OBDUCK_CHECK_EQ(std::string(plan_status_name(plan_of(text, plan))), std::string("OK"));
    OBDUCK_CHECK_EQ(plan.group_count, std::size_t{2});
    for (std::size_t index = 0; index < plan.group_count; index = index + 1) {
        OBDUCK_CHECK((plan.groups[index].members & 0x0002) == 0);
    }
    OBDUCK_CHECK_EQ(std::string(plan.units[1]), std::string());
}

OBDUCK_TEST(a_rate_with_no_period_publishes_nothing) {
    TopicPlan plan;
    const std::string text = replaced(committed_dictionary(), "group.polled_obd.rate_hz=5",
                                      "group.polled_obd.rate_hz=5000");
    const PlanStatus status = plan_of(text, plan);
    // The parser may refuse the rate itself; either way there is no plan.
    OBDUCK_CHECK(status != PlanStatus::OK);
}
