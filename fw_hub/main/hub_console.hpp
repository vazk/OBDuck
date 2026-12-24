#pragma once

// What a directly attached Console reaches on the Hub beyond provisioning: live telemetry from
// the Hub's own RT (gate G2, D-081), and ExecuteCommand (step 7, D-082).
//
// The rules are host-tested in hub_runtime (the view and the commands) and usb_protocol (the
// subscription, the single-slot publisher, and ExecuteCommand's checks through
// boot_identity::CommandTarget). This file is the device glue: it reads the view's layout and
// the one telemetry plan out of the active dictionary at boot, hangs the view on the RT
// publisher, whose task then feeds it, and hands product_stack the commands. The product task
// sends what the view publishes and runs the commands; neither task waits for the other.

#include "obduck/product_stack/product_stack.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"

namespace obduck_hub {
namespace console {

// product_stack's boot handler: reads the layout and the plan from the active dictionary,
// before a commit can reuse the bundle's storage.
void on_configuration(const obduck::product_stack::BootConfiguration& configuration, void* context);

// Hangs the view on the publisher. Before the publisher starts; does nothing when the active
// configuration gave no layout, so an unprovisioned Hub serves no events.
void attach(obduck::rt_publisher::HubPublisher& publisher);

// The Hub's domain behind ExecuteCommand, for product_stack's Config. It drives the RT
// publisher, which exists whether or not the radio starts.
obduck::usb_protocol::CommandExecutor& command_executor();

}  // namespace console
}  // namespace obduck_hub
