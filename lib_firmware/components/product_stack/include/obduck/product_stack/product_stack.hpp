#pragma once

// The device's product-protocol stack: flash partitions, provisioning stores, dispatcher,
// session and pump, built once at boot and served by a task of its own.
//
// docs/17-mvp-usb-protocol.md is what it implements; the pieces are host-tested in their own
// components. A device supplies who it is, and one ByteOutput; USB composition stays the
// application's, because a Hub has two CDC interfaces and a Gauge has its own pair.
//
// Failure model. If the partitions are missing or too small, the Dispatcher still exists:
// Hello answers and reports the storage fault, BeginProvision is refused with
// STAGING_UNAVAILABLE. Nothing about a board with a bad partition table should make it
// silently unreachable.

#include "obduck/usb_transport/product_session.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace product_stack {

struct Config {
    // usb_protocol's device kind, and the matching obduck_ctl_DeviceRole. Two names for one
    // fact because the protocol and the bundle's schema name it separately.
    uint32_t device_kind = 0;
    uint32_t bundle_role = 0;
    // The hardware string a bundle's `hardware` field must equal, reported by Hello in
    // `hardware_revision`. At most 24 characters.
    const char* hardware = "";
    const char* task_name = "product";
    // Where responses go. Must outlive the stack: the application's TinyUSB output is a static.
    usb_transport::ByteOutput* output = nullptr;
};

// Builds the stack and starts its task. Run this before USB starts, so the first byte has
// somewhere to go. False only when the task or a buffer could not be created.
bool start(const Config& config);

// From the application's USB callbacks (the TinyUSB task).
void received(const uint8_t* bytes, std::size_t length);
void line_state(bool connected);

}  // namespace product_stack
}  // namespace obduck
