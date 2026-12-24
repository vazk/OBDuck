#pragma once

// The provisioning half of CommitProvision: validate the staged bundle, persist it, and only
// then tell the dispatcher it is active (D-068).
//
// usb_protocol's dispatcher owns the transaction - the manifest, the chunks, the length and
// SHA-256 check - and knows nothing about what a configuration is. This class knows exactly
// that and nothing about the transaction. It is the whole of the seam between them.
//
// D-086. A device that holds a configuration stays in that configuration's project: a bundle of
// another project is refused WRONG_TARGET, as BeginProvision refuses its manifest. The project
// is read from the store at commit, so a configuration that no longer validates still holds the
// device in its project.
//
// Every refusal maps onto the shared detail registry, reusing a code where one fits and
// otherwise reporting BUNDLE_CONTENT_INVALID with the precise rule in human_detail. A roster
// error also names the entry, because "KEY_INVALID" with eight Gauges in the roster is not
// something an operator can act on.
//
// Storage is the caller's: the staged bytes are read into `bundle_buffer` and decoded into
// `decoded`, both several kilobytes and both static on a device.

#include "obduck/provisioning/bundle.hpp"
#include "obduck/provisioning/config_store.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace provisioning {

// What the device knows about itself before any bundle arrives. Its stable ID is not here: a
// factory-fresh device has none, and the manifest supplies the one being assigned.
struct DeviceIdentity {
    uint32_t role = 0;              // obduck_ctl_DeviceRole
    const char* hardware = "";      // NUL terminated; must outlive the activator
};

class UsbBundleActivator : public usb_protocol::ConfigurationActivator {
public:
    UsbBundleActivator(ConfigStore& store, const DictionaryCheck& dictionary,
                       const DeviceIdentity& identity, uint8_t* bundle_buffer,
                       std::size_t bundle_buffer_bytes, Bundle& decoded);

    usb_protocol::ActivationResult activate(const usb_protocol::StagingStore& staging,
                                            std::size_t length,
                                            const usb_protocol::BundleManifest& manifest) override;

private:
    // The project of the configuration the store holds, decoded into `decoded_`. False when it
    // holds none, or one this device cannot read or decode.
    bool read_active_project(uint8_t* project_out);

    usb_protocol::ActivationResult refuse(usb_protocol::StatusCode status,
                                          usb_protocol::DetailCode detail, const char* rule,
                                          uint8_t roster_index = ROSTER_INDEX_NONE);

    ConfigStore& store_;
    const DictionaryCheck& dictionary_;
    DeviceIdentity identity_;
    uint8_t* buffer_;
    std::size_t buffer_bytes_;
    Bundle& decoded_;

    // The reason handed back must outlive activate(), so it is formatted here.
    char reason_[64] = {};
};

}  // namespace provisioning
}  // namespace obduck
