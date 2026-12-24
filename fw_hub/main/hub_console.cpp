#include "hub_console.hpp"

#include "hub_radio.hpp"

#include "obduck/hub_runtime/commands.hpp"
#include "obduck/hub_runtime/telemetry_view.hpp"
#include "obduck/product_stack/telemetry_layout.hpp"

#include "esp_log.h"

namespace obduck_hub {
namespace console {
namespace {

using namespace obduck;

const char* TAG = "hub_console";

// The product stack's subscription and its single-slot publisher. Both are read and written
// from the RT task here and from the product task there, which is what they are built for:
// plain words for the subscription, a lock-free handoff for the event.
class ProductStackOutlet final : public hub_runtime::TelemetryOutlet {
public:
    uint32_t granted_hz() const override {
        return product_stack::telemetry_subscribed() ? product_stack::telemetry_granted_hz() : 0;
    }

    void publish(const usb_protocol::TelemetryEvent& event) override {
        usb_protocol::TelemetryPublisher* publisher = product_stack::telemetry();
        if (publisher != nullptr) {
            publisher->publish(event);
        }
    }
};

ProductStackOutlet g_outlet;
hub_runtime::HubTelemetry g_view(g_outlet);

// Built on first use, in app_main, by when hub_radio's publisher exists.
hub_runtime::HubCommands& commands() {
    static hub_runtime::HubCommands instance(obduck_hub::radio::publisher());
    return instance;
}

}  // namespace

void on_configuration(const product_stack::BootConfiguration& configuration, void* context) {
    (void)context;
    const provisioning::Bundle* bundle = configuration.bundle;
    if (bundle == nullptr || configuration.state == nullptr) {
        return;
    }
    hub_runtime::TelemetryLayout layout;
    const product_stack::PlanStatus status = product_stack::telemetry_layout_from_dictionary(
        bundle->signal_dictionary.bytes, bundle->signal_dictionary.size, layout);
    // The identity provisioning computed from these same bytes, which every event names
    // (invariant 1).
    if (status != product_stack::PlanStatus::OK ||
        !g_view.attach(layout, configuration.state->dictionary_sha256)) {
        ESP_LOGE(TAG, "the provisioned dictionary gives no telemetry layout (%s): no live events",
                 product_stack::plan_status_name(status));
        return;
    }
    // The one telemetry plan this Hub holds is its dictionary's topic (docs/17).
    commands().set_plan(layout.topic_id);
}

void attach(rt_publisher::HubPublisher& publisher) {
    if (g_view.is_attached()) {
        publisher.set_observer(&g_view);
    }
}

usb_protocol::CommandExecutor& command_executor() {
    return commands();
}

}  // namespace console
}  // namespace obduck_hub
