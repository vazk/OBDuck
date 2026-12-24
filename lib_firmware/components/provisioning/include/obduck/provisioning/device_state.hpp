#pragma once

// What a booting device reports about itself, read from its active configuration.
//
// docs/17 Hello reports: device kind, hardware revision, firmware version, factory Wi-Fi MAC,
// stable device ID if assigned, active project ID and revision if assigned, and limits. Half
// of that is the device's own physical identity and belongs to the application; the other
// half - device ID, project ID, revision, dictionary identity - comes from the configuration
// the last commit activated. This function is that second half, and nothing else writes it
// at boot.
//
// Before and after provisioning, as a Console sees it:
//
//                          factory              provisioned
//   device_id              empty                the assigned stable ID
//   project_id, revision   empty, 0             from the active bundle
//   provisioning_state     FACTORY              PROVISIONED
//   factory_wifi_mac       the factory MAC      unchanged
//   dictionary_sha256      empty                SHA-256 of the bundle's dictionary text
//
// A configuration that the digest says is whole but no longer validates - the firmware's rules
// changed, the bundle was written for different hardware - does not get to run: invariant 1,
// never act on what you cannot prove you understand. It is reported as configuration_fault with
// its stored device ID, project ID and revision, and no dictionary or active bytes: the device
// is still that project's, and is reprovisioned only within it (D-086). One that does not decode
// reports no project.

#include "obduck/provisioning/bundle.hpp"
#include "obduck/provisioning/config_store.hpp"
#include "obduck/provisioning/usb_activator.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace provisioning {

// `state` arrives carrying the device's own facts (kind, hardware revision, firmware version,
// factory MAC, boot nonce) and leaves with the configuration's half filled in. Returns true
// only when an active configuration was loaded and validated. `buffer` must hold the largest
// bundle; it and `decoded` are the caller's, static on a device.
bool load_active_configuration(const ConfigStore& store, const DictionaryCheck& dictionary,
                               const DeviceIdentity& identity, uint8_t* buffer,
                               std::size_t buffer_bytes, Bundle& decoded,
                               usb_protocol::DeviceState& state);

}  // namespace provisioning
}  // namespace obduck
