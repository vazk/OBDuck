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

#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/provisioning/bundle.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/telemetry.hpp"
#include "obduck/usb_transport/product_session.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_ui {
struct DisplayLayout;
}  // namespace gauge_ui

namespace product_stack {

// What the application's radio needs from the active configuration, handed over once at boot
// before the product task starts. A later commit decodes into the same storage, so the
// application copies what it needs during the call and keeps no pointer.
struct BootConfiguration {
    // The validated active bundle, or null on a factory device or one whose configuration
    // does not validate (configuration_fault in GetStatus says which).
    const provisioning::Bundle* bundle = nullptr;
    // What Hello and GetStatus report, including this boot's nonce (D-045).
    const usb_protocol::DeviceState* state = nullptr;
};

using ConfigurationHandler = void (*)(const BootConfiguration& configuration, void* context);

// What a Gauge shows after this boot's display-bundle selection (D-094), handed over once inside
// start(), after on_configuration and before the product task starts.
struct BootDisplay {
    // The installed layout the boot chose, or null. It lives for the program: no commit writes
    // it, because a commit's activation is the restart.
    const gauge_ui::DisplayLayout* layout = nullptr;
    // A provisioned Gauge with no acceptable installed layout: show the built-in layout, with a
    // notice (Q8). With neither this nor `layout`, the Gauge is FACTORY or FAULTED and shows
    // its waiting screen.
    bool built_in_layout = false;
};

using DisplayHandler = void (*)(const BootDisplay& display, void* context);

struct Config {
    // usb_protocol's device kind, and the matching obduck_ctl_DeviceRole. Two names for one
    // fact because the protocol and the bundle's schema name it separately.
    uint32_t device_kind = 0;
    uint32_t bundle_role = 0;
    // The hardware string a bundle's `hardware` field must equal, reported by Hello in
    // `hardware_revision`. At most 32 characters (D-093).
    const char* hardware = "";
    const char* task_name = "product";
    // Where responses go. Must outlive the stack: the application's TinyUSB output is a static.
    usb_transport::ByteOutput* output = nullptr;
    // Optional: told about the active configuration once, inside start().
    ConfigurationHandler on_configuration = nullptr;
    void* configuration_context = nullptr;
    // Optional: the live half of GetStatus, such as whether RT is flowing. Must outlive the
    // stack.
    const usb_protocol::StatusSource* status_source = nullptr;
    // Optional: the Hub's domain behind ExecuteCommand (MVP-PLAN.md step 7). Without one,
    // ExecuteCommand is answered as not implemented, as a Gauge or Bridge answers it. Must
    // outlive the stack.
    usb_protocol::CommandExecutor* command_executor = nullptr;
    // A Gauge's display bundles (D-094): the disp_a, disp_b and disp_stage partitions, the
    // boot selection, and the object family and IdentifyGauge on the dispatcher
    // (gauge_display.hpp). A Hub and a Bridge leave it off, and their dispatchers answer the
    // family NOT_IMPLEMENTED_IN_THIS_BUILD.
    bool display_bundles = false;
    // Optional, with display_bundles: told what to show, once, inside start().
    DisplayHandler on_display = nullptr;
    void* display_context = nullptr;
};

// Builds the stack and starts its task. Run this before USB starts, so the first byte has
// somewhere to go. False only when the task or a buffer could not be created.
bool start(const Config& config);

// A Gauge's panel identified as this obduck.display.DisplayProfile (D-094). Until it is called,
// every display bundle and IdentifyGauge are refused DISPLAY_UNAVAILABLE. Any task; a no-op
// without display_bundles.
void set_display_profile(uint32_t wire_profile);

// Whether IdentifyGauge's pattern should show now. The render task's question; false without
// display_bundles.
bool identify_showing();

// From the application's USB callbacks (the TinyUSB task).
void received(const uint8_t* bytes, std::size_t length);
void line_state(bool connected);

// This boot's command target: its nonce and the result cache ExecuteCommand uses (D-082).
// Null before a successful start(). Not thread-safe. The radio's ctl dispatch may share it for
// GetStatus, which reads only what start() wrote; anything that records a result runs on the
// product task, or is serialised with it by whoever adds it.
boot_identity::CommandTarget* command_target();

// Live telemetry, for a device that serves it: the receive-only Bridge (D-069) from the Hub's
// broadcast, and the Hub from its own RT (D-081). The publisher is single-producer, so one
// task publishes; the product task sends what it holds to a subscribed Console. Null before
// a successful start().
usb_protocol::TelemetryPublisher* telemetry();

// Whether a Console is subscribed now, and the rate it was granted. Plain words, read from
// any task; a stale read costs one event at most.
bool telemetry_subscribed();
uint32_t telemetry_granted_hz();

}  // namespace product_stack
}  // namespace obduck
