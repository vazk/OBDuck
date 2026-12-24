#pragma once

// The per-device provisioning bundle: decode it within its bounds, then decide whether this
// device may activate it.
//
// Normative: D-068, and docs/17-mvp-usb-protocol.md section "Bundle contents - format 1".
// This is what CommitProvision means by "all nested fields, permissions, schema references,
// keys, and device limits validate" (transaction step 5). A bundle that fails here is never
// activated, so a device either runs the configuration it had or the one it was given - never
// a half-checked one.
//
// Every rule lives in one function, validate_bundle(), and it reports the FIRST rule broken.
// First, not all: a device refuses at the first thing it cannot accept, and a single named
// reason is what a Console can show and a test can assert.
//
// THE DECODED BUNDLE IS THE CALLER'S. The generated struct holds an 8 KB dictionary, which is
// fine on a laptop stack and not on an ESP32 task stack, so the caller supplies the storage
// and this component holds none. On a device it belongs in static storage.
//
// THE DICTIONARY PARSER IS INJECTED. It lives in gauge_ui today, and the Hub needs it as much
// as the Gauge does. Taking it as an interface, like the digest and staging store in
// usb_protocol's dispatcher, keeps a provisioning component from depending on a display one.

#include "provisioning.pb.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace provisioning {

// The only bundle format this build understands.
constexpr uint32_t BUNDLE_FORMAT_VERSION = 1;

constexpr std::size_t STABLE_ID_BYTES = 16;
constexpr std::size_t KEY_BYTES = 32;
constexpr std::size_t MAC_BYTES = 6;

// 16-v1-wireless-provisioning.md: the channels usable in every deployment region.
constexpr uint32_t ESPNOW_CHANNEL_MIN = 1;
constexpr uint32_t ESPNOW_CHANNEL_MAX = 11;

using Bundle = obduck_provisioning_ProvisioningBundle;

enum class BundleError : uint8_t {
    OK = 0,
    // Not a ProvisioningBundle within the bounds in schema/provisioning.options.
    DECODE_FAILED,
    // A format this build does not implement.
    FORMAT_UNSUPPORTED,
    // Addressed to a different device, role or hardware.
    WRONG_DEVICE,
    WRONG_ROLE,
    WRONG_HARDWARE,
    // Disagrees with the manifest the transaction was opened with.
    PROJECT_MISMATCH,
    REVISION_MISMATCH,
    // Older than the configuration already active. Equal is allowed: committing the
    // already-active revision is idempotent (docs/17).
    ROLLBACK,
    // This build provisions a Hub, a Gauge and a receive-only Bridge (D-069), nothing else.
    ROLE_UNSUPPORTED,
    // The role needs a section the bundle lacks, or carries one the role must not have.
    SECTION_MISSING,
    SECTION_FORBIDDEN,
    // A key that is not exactly 32 bytes, or is all zero.
    KEY_INVALID,
    // A stable or project ID that is not exactly 16 bytes, or is all zero.
    ID_INVALID,
    // A Gauge naming itself as its Hub, a roster naming the Hub, or a roster naming one
    // Gauge twice.
    ID_CONFLICT,
    // A MAC that is not six bytes, is all zero, or is a group address.
    MAC_INVALID,
    // A roster entry that is not a Gauge.
    ROSTER_ROLE_INVALID,
    CHANNEL_INVALID,
    // Empty, or refused by the injected canonical parser.
    DICTIONARY_INVALID,
    // D-084. A Gauge's own logical address, or a roster entry's, that is outside 0x20 to 0x3F
    // (zero included), or a Hub's or Bridge's bundle carrying a nonzero address of its own.
    ADDRESS_INVALID,
    // Two roster entries with one logical address. Names the second.
    ADDRESS_CONFLICT,
    // D-086. Two roster entries with one factory MAC: the link holds one native peer per MAC,
    // so the second would take over the first's. Names the second.
    MAC_CONFLICT,
    // D-086. The device holds a configuration of another project. Moving a device to another
    // project takes the gesture, never a provisioning transaction.
    WRONG_PROJECT
};

const char* bundle_error_name(BundleError error);

// The canonical dictionary parser, supplied by the application. Returns true only for text
// that parses as obduck/sigdict-canonical/v1.
class DictionaryCheck {
public:
    virtual ~DictionaryCheck() = default;
    virtual bool is_canonical(const uint8_t* text, std::size_t length) const = 0;
};

// What the bundle is checked against. Pointers are the caller's and must outlive the call.
struct BundleExpectation {
    // The stable ID the transaction's manifest targets - NOT necessarily one the device already
    // holds. A factory-fresh device has no stable ID until its first commit assigns one, so for
    // it this is the assignment. On a device that has one, BeginProvision has already required
    // the manifest to target it, so matching the manifest here matches the device too.
    const uint8_t* device_id = nullptr;         // STABLE_ID_BYTES

    // The device's own role and hardware string.
    uint32_t role = 0;                          // obduck_ctl_DeviceRole
    const char* hardware = nullptr;             // NUL terminated

    // The manifest the transaction was opened with.
    const uint8_t* project_id = nullptr;        // STABLE_ID_BYTES
    uint32_t project_revision = 0;

    // The configuration already active, if there is one.
    bool has_active = false;
    uint32_t active_revision = 0;
    // The project of the configuration the device holds, whether or not it still validates, or
    // null when it holds none whose project can be read (D-086).
    const uint8_t* active_project_id = nullptr;  // STABLE_ID_BYTES
};

struct BundleValidation {
    BundleError error = BundleError::OK;
    // The roster entry the error is about, or ROSTER_INDEX_NONE.
    uint8_t roster_index = 0xFFu;

    bool ok() const {
        return error == BundleError::OK;
    }
};

constexpr uint8_t ROSTER_INDEX_NONE = 0xFFu;

// Decodes `data` into `bundle_out` and validates it. `bundle_out` is written even on failure;
// only an OK result means it may be used.
BundleValidation validate_bundle(const uint8_t* data, std::size_t length,
                                 const BundleExpectation& expected,
                                 const DictionaryCheck& dictionary, Bundle& bundle_out);

}  // namespace provisioning
}  // namespace obduck
