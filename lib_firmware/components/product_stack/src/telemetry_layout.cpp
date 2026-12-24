// The Hub's Console-view layout from its provisioned dictionary. See telemetry_layout.hpp.

#include "obduck/product_stack/telemetry_layout.hpp"

#include "obduck/gauge_ui/dictionary.hpp"

namespace obduck {
namespace product_stack {
namespace {

static_assert(hub_runtime::MAX_GROUPS == gauge_ui::MAX_ACQUISITION_GROUPS,
              "the view holds as many groups as the runtime dictionary may declare");
static_assert(hub_runtime::MAX_SLOTS == gauge_ui::MAX_SLOTS_PER_TOPIC,
              "the view holds every slot of the topic");

// Several kilobytes: static, not on the caller's stack. Boot and the host tests are the only
// callers, and neither calls concurrently.
gauge_ui::SignalDictionary g_dictionary;

}  // namespace

PlanStatus telemetry_layout_from_dictionary(const uint8_t* text, std::size_t length,
                                            hub_runtime::TelemetryLayout& layout) {
    layout = hub_runtime::TelemetryLayout();
    if (g_dictionary.parse(text, length) != gauge_ui::ParseStatus::OK) {
        g_dictionary.reset();
        return PlanStatus::NOT_CANONICAL;
    }

    layout.topic_id = g_dictionary.topic_id();
    layout.group_count = g_dictionary.group_count();
    for (uint8_t slot = 0; slot < gauge_ui::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        const gauge_ui::SignalDescriptor* descriptor = g_dictionary.descriptor_for_slot(slot);
        if (descriptor == nullptr || descriptor->status != gauge_ui::SignalStatus::ACTIVE ||
            descriptor->group_index >= layout.group_count) {
            continue;
        }
        layout.active_slots = static_cast<uint16_t>(layout.active_slots | (1u << slot));
        layout.slot_group[slot] = descriptor->group_index;
        layout.slot_max_age_ms[slot] = descriptor->max_age_ms;
    }
    g_dictionary.reset();

    if (!hub_runtime::layout_is_valid(layout)) {
        layout = hub_runtime::TelemetryLayout();
        return PlanStatus::NOTHING_TO_PUBLISH;
    }
    return PlanStatus::OK;
}

}  // namespace product_stack
}  // namespace obduck
