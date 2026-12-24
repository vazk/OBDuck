#pragma once

// What a directly attached Console reaches on the Hub beyond provisioning: live telemetry from
// the Hub's own RT (gate G2, D-081).
//
// The rules are host-tested in hub_runtime (the view) and usb_protocol (the subscription and
// the single-slot publisher). This file is the device glue: it reads the view's layout out of
// the active dictionary at boot and hangs the view on the RT publisher, whose task then feeds
// it. The product task sends what the view publishes; neither task waits for the other.

#include "obduck/product_stack/product_stack.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"

namespace obduck_hub {
namespace console {

// product_stack's boot handler: reads the layout from the active dictionary, before a commit
// can reuse the bundle's storage.
void on_configuration(const obduck::product_stack::BootConfiguration& configuration, void* context);

// Hangs the view on the publisher. Before the publisher starts; does nothing when the active
// configuration gave no layout, so an unprovisioned Hub serves no events.
void attach(obduck::rt_publisher::HubPublisher& publisher);

}  // namespace console
}  // namespace obduck_hub
