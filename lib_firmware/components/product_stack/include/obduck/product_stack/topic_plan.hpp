#pragma once

// The Hub's RT plan from its provisioned dictionary.
//
// rt_publisher takes the dictionary as a TopicPlan so that fw_hub never depends on gauge_ui,
// the Gauge's display component. Something still has to read the dictionary, and that is the
// injected canonical parser product_stack already holds for provisioning (D-068). This is
// the one function that turns its result into a plan, kept apart from the device-only stack
// so it builds and is tested on the host.

#include "obduck/rt_publisher/rt_publisher.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace product_stack {

enum class PlanStatus : uint8_t {
    OK = 0,
    // The text is not a canonical v1 dictionary.
    NOT_CANONICAL = 1,
    // It parses but declares nothing publishable: no active signal, or a group whose rate
    // gives no period.
    NOTHING_TO_PUBLISH = 2
};

const char* plan_status_name(PlanStatus status);

// Parses `text` and fills `plan`: one group per declared acquisition group that has an
// active member, in declaration order, with its active members and its rate as a period, and
// each active slot's unit. Retired slots are never members and carry no unit. `plan.dict_id`
// is rt_publisher::MVP_DICT_ID.
PlanStatus topic_plan_from_dictionary(const uint8_t* text, std::size_t length,
                                      rt_publisher::TopicPlan& plan);

}  // namespace product_stack
}  // namespace obduck
