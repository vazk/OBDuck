#pragma once

// What the Hub's Console view needs from its provisioned dictionary (D-081).
//
// hub_runtime's HubTelemetry takes the dictionary as a TelemetryLayout for the reason
// rt_publisher takes a TopicPlan: fw_hub must not depend on gauge_ui. This reads the layout
// with the same canonical parser, kept apart from the device-only stack so it builds and is
// tested on the host.

#include "obduck/hub_runtime/telemetry_view.hpp"
#include "obduck/product_stack/topic_plan.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace product_stack {

// Parses `text` and fills `layout`: the topic, every declared group in the dictionary's order,
// and every active slot with its group's index and its own max_age_ms. NOT_CANONICAL for text that does
// not parse; NOTHING_TO_PUBLISH for a dictionary with no active slot.
PlanStatus telemetry_layout_from_dictionary(const uint8_t* text, std::size_t length,
                                            hub_runtime::TelemetryLayout& layout);

}  // namespace product_stack
}  // namespace obduck
