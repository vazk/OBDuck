#pragma once

// The Gauge's display bundles: which slot it shows after a restart, how a commit keeps the one
// on screen, and the object family's two seams for this object type (D-094,
// docs/17-mvp-usb-protocol.md § Object transfer and layout install).
//
// BOOT. select_at_boot() runs once, after the configuration loads and before the product task
// starts, so no commit can run while it reads. It tries the slots whose digest verifies, newest
// first, under the format's boot rules, and shows the first it accepts:
//
//   the newest is accepted                          ACTIVE
//   the newest was torn by a power cut               ACTIVE, from the other (it never verified)
//   the newest is refused, the other accepted        FELL_BACK, boot_detail names the rule
//   neither is accepted                              REFUSED, the built-in layout (Q8)
//   nothing is stored for this device                NONE, the built-in layout
//   FACTORY: no stable ID to match                   NONE, nothing rendered
//
// A slot whose bundle names another stable ID is "not stored for this device" (docs/17: after
// the provisioning partitions are erased those bundles "are ignored"). It never makes a boot
// FELL_BACK or REFUSED on its own.
//
// COMMIT. A commit always writes the slot NOT IN USE - the one not on screen - with a sequence
// one above the highest valid slot's, so the next boot tries it first. After a FELL_BACK boot
// that is the refused slot, never the layout on screen. ConfigStore's rule, "the slot that is
// not the newest", would erase it.
//
// INSTALL. DisplayBundleActivator is the usb_protocol::ObjectActivator for display bundles:
// it reads the verified staged bytes, checks them at the install stage, and persists them. It
// never touches the slot on screen; activation is the restart that follows.
//
// Every buffer is in one DisplayBundleWorkspace the caller allocates once (from PSRAM on a
// Gauge). Boot selection and a commit both run on the product task and never overlap, so they
// share it.

#include "obduck/display_bundle/bundle.hpp"
#include "obduck/display_bundle/slot_store.hpp"
#include "obduck/usb_protocol/object_service.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace display_bundle {

// D-094 appended these to the detail registry dispatcher.hpp numbers. usb_protocol names them
// in its own change; the numbers are frozen, so this component may use them first.
constexpr uint32_t DETAIL_OBJECT_TYPE_UNSUPPORTED = 25;
constexpr uint32_t DETAIL_NOT_PROVISIONED = 26;
constexpr uint32_t DETAIL_DISPLAY_UNAVAILABLE = 27;

// What a bundle is checked against, as this boot knows it.
class DisplayTarget {
public:
    // From the active configuration, before select_at_boot(). `device_id` is the 16-byte stable
    // ID, or nullptr when the Gauge holds no configuration; `dictionary` is the PARSED
    // provisioned dictionary, bound or not. Both must outlive this object. `hardware` is the
    // board's string, NUL terminated, and is known even in FACTORY.
    void set_configuration(const uint8_t* device_id, const char* hardware,
                           const gauge_ui::SignalDictionary* dictionary);

    // The panel's obduck.display.DisplayProfile, when the display starts. Callable from any
    // task. UNSPECIFIED, the initial value, means the panel did not identify.
    void set_display_profile(uint32_t wire_profile) {
        display_profile_.store(wire_profile, std::memory_order_release);
    }

    uint32_t display_profile() const {
        return display_profile_.load(std::memory_order_acquire);
    }

    const uint8_t* device_id() const {
        return device_id_;
    }

    const char* hardware() const {
        return hardware_;
    }

    const gauge_ui::SignalDictionary* dictionary() const {
        return dictionary_;
    }

    bool provisioned() const {
        return device_id_ != nullptr && dictionary_ != nullptr && dictionary_->is_parsed();
    }

private:
    const uint8_t* device_id_ = nullptr;
    const char* hardware_ = "";
    const gauge_ui::SignalDictionary* dictionary_ = nullptr;
    std::atomic<uint32_t> display_profile_{usb_protocol::DISPLAY_PROFILE_UNSPECIFIED};
};

struct DisplayBundleWorkspace {
    // The bundle being judged: read from staging at a commit, from a slot at boot.
    uint8_t encoded[usb_protocol::MAX_DISPLAY_BUNDLE_BYTES];
    DecodedBundle decoded;
    // The model a bundle decodes into while it is judged.
    gauge_ui::DisplayLayout candidate;
    // The slot store's: header and payload, which its digest covers as one run.
    uint8_t slot_work[DISPLAY_SLOT_HEADER_BYTES + usb_protocol::MAX_DISPLAY_BUNDLE_BYTES];
};

// One slot as this boot judged it.
struct SlotRecord {
    SlotInfo info;
    bool checked = false;
    BundleVerdict verdict;
    // Accepted by the boot rules for this device.
    bool accepted = false;
    bool has_dictionary_sha256 = false;
    uint8_t dictionary_sha256[DICTIONARY_SHA256_BYTES] = {};
};

class DisplayBundleStore {
public:
    DisplayBundleStore(provisioning::SlotStorage& storage, DisplayBundleWorkspace& workspace);

    // Chooses the layout this boot shows. True when `layout_out` holds the chosen bundle's
    // model; false means the built-in layout (built_in_layout()) or, in FACTORY, nothing.
    bool select_at_boot(const DisplayTarget& target, gauge_ui::DisplayLayout& layout_out);

    // Persists `payload`, already accepted at the install stage, to the slot not in use. It
    // becomes the active object; the slot on screen is untouched.
    provisioning::StoreError commit(const uint8_t* payload, std::size_t length,
                                    uint32_t object_format, const uint8_t* dictionary_sha256);

    // The slot on screen this boot, or DISPLAY_SLOT_NONE.
    uint8_t in_use_slot() const {
        return in_use_slot_;
    }

    // The slot the next boot will try first and accept: the one on screen, or the one a
    // commit wrote since. DISPLAY_SLOT_NONE when there is none.
    uint8_t active_slot() const {
        return active_slot_;
    }

    const SlotRecord& record(uint8_t slot) const {
        return records_[slot < DISPLAY_SLOT_COUNT ? slot : 0];
    }

    uint32_t boot_outcome() const {
        return boot_outcome_;
    }

    // The rule that refused the newest slot, for FELL_BACK, REFUSED, and a NONE that found only
    // another device's bundles. OK otherwise.
    BundleRule boot_rule() const {
        return boot_rule_;
    }

    bool built_in_layout() const {
        return built_in_layout_;
    }

    std::size_t max_payload() const {
        return slots_.max_payload();
    }

    DisplayBundleWorkspace& workspace() {
        return workspace_;
    }

private:
    void judge(uint8_t slot, const DisplayTarget& target);

    DisplayBundleWorkspace& workspace_;
    DisplaySlotStore slots_;
    SlotRecord records_[DISPLAY_SLOT_COUNT];
    uint8_t in_use_slot_ = DISPLAY_SLOT_NONE;
    uint8_t active_slot_ = DISPLAY_SLOT_NONE;
    uint32_t boot_outcome_ = usb_protocol::OBJECT_BOOT_OUTCOME_UNSPECIFIED;
    BundleRule boot_rule_ = BundleRule::OK;
    bool built_in_layout_ = false;
};

class DisplayBundleActivator : public usb_protocol::ObjectActivator {
public:
    DisplayBundleActivator(DisplayBundleStore& store, const DisplayTarget& target);

    // A refusal's reason begins with docs/14's rule name, such as
    // "STYLE_KIND_MISMATCH view 1 widget 2 style 0". Staged bytes equal to the active object
    // answer OK and already_active, and write nothing.
    usb_protocol::ObjectActivationResult activate(
        const usb_protocol::ObjectStagingStore& staging, std::size_t length,
        const usb_protocol::ObjectManifest& manifest) override;

    bool matches_active(const usb_protocol::Sha256& sha256,
                        uint64_t encoded_size) const override;

private:
    usb_protocol::ObjectActivationResult refuse(usb_protocol::StatusCode status,
                                                uint32_t detail, const char* rule,
                                                const BundleVerdict* verdict = nullptr);

    DisplayBundleStore& store_;
    const DisplayTarget& target_;
    // The reason handed back must outlive activate(), so it is formatted here.
    char reason_[80] = {};
};

class DisplayBundleStatus : public usb_protocol::ObjectStatusSource {
public:
    DisplayBundleStatus(const DisplayBundleStore& store, const DisplayTarget& target);

    bool accepts(uint32_t object_type) const override;
    void object_status(uint32_t object_type, usb_protocol::ObjectStatus& out) const override;

private:
    const DisplayBundleStore& store_;
    const DisplayTarget& target_;
};

}  // namespace display_bundle
}  // namespace obduck
