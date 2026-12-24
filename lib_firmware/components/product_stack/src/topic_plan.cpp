// The Hub's RT plan from its provisioned dictionary. See topic_plan.hpp.

#include "obduck/product_stack/topic_plan.hpp"

#include "obduck/gauge_ui/dictionary.hpp"

#include <cstring>

namespace obduck {
namespace product_stack {
namespace {

static_assert(rt_publisher::MAX_GROUPS == gauge_ui::MAX_ACQUISITION_GROUPS,
              "the publisher holds as many groups as the runtime dictionary may declare");
static_assert(rt_publisher::MAX_UNIT_BYTES == gauge_ui::MAX_UNIT_BYTES &&
                  wire::MAX_SLOTS_PER_TOPIC == gauge_ui::MAX_SLOTS_PER_TOPIC,
              "each slot's unit is copied into the plan whole, terminator included");

// Several kilobytes: static, not on the caller's stack. Boot and the host tests are the only
// callers, and neither calls concurrently.
gauge_ui::SignalDictionary g_dictionary;

}  // namespace

const char* plan_status_name(PlanStatus status) {
    switch (status) {
        case PlanStatus::OK: return "OK";
        case PlanStatus::NOT_CANONICAL: return "NOT_CANONICAL";
        case PlanStatus::NOTHING_TO_PUBLISH: return "NOTHING_TO_PUBLISH";
    }
    return "UNKNOWN";
}

PlanStatus topic_plan_from_dictionary(const uint8_t* text, std::size_t length,
                                      rt_publisher::TopicPlan& plan) {
    plan = rt_publisher::TopicPlan();
    if (g_dictionary.parse(text, length) != gauge_ui::ParseStatus::OK) {
        g_dictionary.reset();
        return PlanStatus::NOT_CANONICAL;
    }

    uint16_t members[gauge_ui::MAX_ACQUISITION_GROUPS] = {};
    uint16_t booleans = 0;
    for (uint8_t slot = 0; slot < gauge_ui::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        const gauge_ui::SignalDescriptor* descriptor = g_dictionary.descriptor_for_slot(slot);
        if (descriptor == nullptr || descriptor->status != gauge_ui::SignalStatus::ACTIVE ||
            descriptor->group_index >= gauge_ui::MAX_ACQUISITION_GROUPS) {
            continue;
        }
        members[descriptor->group_index] =
            static_cast<uint16_t>(members[descriptor->group_index] | (1u << slot));
        if (descriptor->type == gauge_ui::SignalType::BOOL) {
            booleans = static_cast<uint16_t>(booleans | (1u << slot));
        }
        std::memcpy(plan.units[slot], descriptor->unit, sizeof(plan.units[slot]));
    }

    plan.dict_id = rt_publisher::MVP_DICT_ID;
    plan.topic_id = g_dictionary.topic_id();
    plan.boolean_slots = booleans;
    for (std::size_t index = 0; index < g_dictionary.group_count(); index = index + 1) {
        const gauge_ui::AcquisitionGroup* group = g_dictionary.group_at(index);
        if (group == nullptr || members[index] == 0) {
            // A group with no active member has nothing to publish; it is left out, not sent
            // empty.
            continue;
        }
        const uint32_t period = rt_publisher::period_for_rate(group->rate_hz);
        if (period == 0) {
            g_dictionary.reset();
            plan = rt_publisher::TopicPlan();
            return PlanStatus::NOTHING_TO_PUBLISH;
        }
        rt_publisher::GroupPlan& out = plan.groups[plan.group_count];
        out.members = members[index];
        out.period_ms = period;
        plan.group_count = plan.group_count + 1;
    }
    g_dictionary.reset();

    if (!rt_publisher::plan_is_valid(plan)) {
        plan = rt_publisher::TopicPlan();
        return PlanStatus::NOTHING_TO_PUBLISH;
    }
    return PlanStatus::OK;
}

}  // namespace product_stack
}  // namespace obduck
