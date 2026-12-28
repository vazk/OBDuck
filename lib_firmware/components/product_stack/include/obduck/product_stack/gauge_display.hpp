#pragma once

// A Gauge's display bundles, assembled (D-094, docs/17-mvp-usb-protocol.md § Object transfer and
// layout install): the display slots, the object staging slot, the activator, the status source
// and IdentifyGauge, built over storage the caller names, so the device builds it over the
// disp_a, disp_b and disp_stage partitions and the host tests over simulated flash.
//
// Every rule is display_bundle's, object_store's or usb_protocol's. What this adds is the order,
// which display_bundle's notes fix, and which nothing would check if each application wrote it:
//
//   1. the workspace and the DisplayTarget exist          (the caller's memory; this object)
//   2. DisplayTarget::set_configuration()                 boot(), from the active configuration
//   3. the DisplayBundleStore over the two display slots  this object, over `slots`
//   4. DisplayBundleStore::select_at_boot()               boot(), before the product task
//   5. DisplayTarget::set_display_profile()               when the panel identifies, any task
//   6. the ObjectService the dispatcher is given          service(), with staging over disp_stage
//
// boot() runs once, inside product_stack::start(), after the configuration loads and before the
// product task exists, so no commit can run while the slots are read.
//
// A FACTORY Gauge, and a FAULTED one (D-087), have no configuration: boot(state, bundle, ...)
// decides so, and hands the display no stable ID for a bundle to name, so nothing is considered
// and nothing is chosen, and the application shows its waiting screen. A provisioned Gauge with no acceptable bundle is told to show its built-in
// layout with a notice (Q8).
//
// MEMORY. Nothing here allocates. The workspace (about 115 KB), the parsed dictionary and the
// chosen layout are the caller's, from PSRAM on a Gauge; so is this object.

#include "obduck/display_bundle/display_store.hpp"
#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/gauge_ui/identify.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck/object_store/flash_object_staging_store.hpp"
#include "obduck/provisioning/bundle.hpp"
#include "obduck/provisioning/config_store.hpp"
#include "obduck/provisioning/staging_store.hpp"
#include "obduck/usb_protocol/object_service.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace product_stack {

// The dispatcher's whole-object digest buffers what it hashes (BufferedSha256Digest), and it is
// shared with provisioning: on a Gauge it must hold a display bundle as well as a provisioning
// bundle.
constexpr std::size_t DISPLAY_DIGEST_BYTES = usb_protocol::MAX_DISPLAY_BUNDLE_BYTES;

// What the display partitions must hold: a slot is the bundle plus the slot header, staging one
// metadata sectors plus the bundle.
constexpr std::size_t DISPLAY_SLOT_MIN_BYTES =
    display_bundle::DISPLAY_SLOT_PAYLOAD_OFFSET + usb_protocol::MAX_DISPLAY_BUNDLE_BYTES;
constexpr std::size_t DISPLAY_STAGING_MIN_BYTES =
    4096 * object_store::OBJECT_STAGING_METADATA_SECTORS + usb_protocol::MAX_DISPLAY_BUNDLE_BYTES;

// The caller's memory, one block each. All must outlive the GaugeDisplay.
struct GaugeDisplayMemory {
    display_bundle::DisplayBundleWorkspace* workspace = nullptr;
    // The provisioned dictionary, parsed again here so the install check never shares the
    // radio's copy, which another task binds.
    gauge_ui::SignalDictionary* dictionary = nullptr;
    // The layout the boot chooses. No commit writes it: activation is the restart.
    gauge_ui::DisplayLayout* layout = nullptr;
};

class GaugeDisplay : public usb_protocol::IdentifyTarget {
public:
    // Milliseconds, wrapping. IdentifyGauge's deadline runs on it.
    using Clock = uint32_t (*)();

    GaugeDisplay(provisioning::SlotStorage& slots, provisioning::StagingFlash& staging_flash,
                 const GaugeDisplayMemory& memory, Clock clock);

    // Steps 2 and 4, and the staging slot's own boot. `device_id` is the 16-byte stable ID and
    // `dictionary_text` the canonical dictionary, both from the VALIDATED active configuration,
    // or null on a FACTORY or FAULTED Gauge; both are copied. `hardware` is the board's string,
    // NUL terminated, and must outlive this object.
    void boot(const uint8_t* device_id, const char* hardware, const uint8_t* dictionary_text,
              std::size_t dictionary_length);

    // The same, from what product_stack::start() loaded: the device's state and the decoded
    // active bundle, or null. This is where FACTORY and FAULTED become "no configuration": the
    // display is handed a stable ID and a dictionary only when a bundle is given, the state
    // names a project and a 16-byte stable ID, and the configuration did not fail at this boot
    // (D-087). A FAULTED device keeps its identities (D-086) and its decoded bundle may be
    // whole, so the fault itself is what refuses it.
    void boot(const usb_protocol::DeviceState& state, const provisioning::Bundle* active_bundle,
              const char* hardware);

    // Step 5: the panel's obduck.display.DisplayProfile. Until it is set, every display bundle
    // and IdentifyGauge are refused DISPLAY_UNAVAILABLE. Callable from any task.
    void set_display_profile(uint32_t wire_profile) {
        target_.set_display_profile(wire_profile);
    }

    // Step 6.
    usb_protocol::ObjectService service();

    // The installed layout this boot chose, or null.
    const gauge_ui::DisplayLayout* installed_layout() const {
        return has_layout_ ? memory_.layout : nullptr;
    }

    // A provisioned Gauge with no acceptable installed layout: show the built-in one, with a
    // notice (D-094 Q8). False on a FACTORY or FAULTED Gauge, which shows its waiting screen.
    bool built_in_layout() const {
        return store_.built_in_layout();
    }

    // Whether boot() was given a configuration it could use.
    bool configured() const {
        return target_.provisioned();
    }

    const display_bundle::DisplayBundleStore& store() const {
        return store_;
    }

    const display_bundle::DisplayTarget& target() const {
        return target_;
    }

    const object_store::FlashObjectStagingStore& staging() const {
        return staging_;
    }

    // IdentifyGauge, on the product task. False while no panel runs.
    bool identify(uint32_t duration_ms) override;

    // Whether the identify pattern shows now. The render task's question.
    bool identifying() const {
        return identify_.showing(clock_());
    }

private:
    GaugeDisplayMemory memory_;
    Clock clock_;
    uint8_t device_id_[display_bundle::DEVICE_ID_BYTES] = {};
    display_bundle::DisplayTarget target_;
    display_bundle::DisplayBundleStore store_;
    display_bundle::DisplayBundleActivator activator_;
    display_bundle::DisplayBundleStatus status_;
    object_store::FlashObjectStagingStore staging_;
    gauge_ui::IdentifyWindow identify_;
    bool has_layout_ = false;
};

}  // namespace product_stack
}  // namespace obduck
