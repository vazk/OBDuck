// The Hub's RT plan, read from the committed dictionary by the real canonical parser.

#include "obduck/product_stack/topic_plan.hpp"

#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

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
}

OBDUCK_TEST(a_rate_with_no_period_publishes_nothing) {
    TopicPlan plan;
    const std::string text = replaced(committed_dictionary(), "group.polled_obd.rate_hz=5",
                                      "group.polled_obd.rate_hz=5000");
    const PlanStatus status = plan_of(text, plan);
    // The parser may refuse the rate itself; either way there is no plan.
    OBDUCK_CHECK(status != PlanStatus::OK);
}
