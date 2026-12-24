#pragma once

// The Hub's radio: RT from a simulated source and the two beacons, under the provisioned
// broadcast key (MVP-PLAN.md step 4b, D-069).
//
// Everything the radio uses comes from the active provisioning bundle: the channel, the
// project and stable IDs, the broadcast key and the dictionary the plan is read from. Nothing
// is compiled in, and the bench's test keys are not linked (D-060). A Hub with no valid
// active configuration never starts Wi-Fi, so it transmits nothing; GetStatus says so by
// reporting the factory state with streaming off, and the log says so in words.
//
// The rules are host-tested elsewhere: rt_publisher (what is sent and when), radio_session
// (how it is protected), product_stack's topic_plan (the plan from the dictionary). This file
// is the device glue: NVS, the epoch, ESP-NOW, a timer and a task.
//
// CAN is not touched. Starting RT never enables vehicle-bus transmission (D-049), and the
// StatusBeacon always reports listen-only.

#include "obduck/product_stack/product_stack.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"

namespace obduck_hub {
namespace radio {

// product_stack's boot handler: copies what the radio needs out of the active configuration.
void on_configuration(const obduck::product_stack::BootConfiguration& configuration, void* context);

// Starts publishing, once, after safe startup (D-049). Returns false, and logs why, when the
// Hub is not provisioned or anything on the way fails; nothing is transmitted then.
bool start();

// What GetStatus reports: streaming while the publisher runs and no Console has stopped RT;
// a configuration fault when the active dictionary gives nothing to publish.
const obduck::usb_protocol::StatusSource& status_source();

// The RT publisher, for what the Console reaches through it (hub_console.hpp). Attach an
// observer before start().
obduck::rt_publisher::HubPublisher& publisher();

// One line for the status task.
void log_status();

}  // namespace radio
}  // namespace obduck_hub
