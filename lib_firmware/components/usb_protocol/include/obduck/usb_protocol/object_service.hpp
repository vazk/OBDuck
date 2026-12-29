#pragma once

// The typed object transfer's seams (D-094, docs/17-mvp-usb-protocol.md § Object transfer and
// layout install): the interfaces between the USB family 0x0060 to 0x0065, which knows a
// transaction and nothing about what an object means, and the components that stage, judge and
// keep objects.
//
// This header is the one file the step 7b slices share. The dispatcher's handlers (usb_protocol)
// call these interfaces; the flash staging store (object_store), the display-bundle activator
// and boot selection (display_bundle), and the Gauge's wiring (product_stack, fw_gauge)
// implement them. It names no nanopb type, no flash driver and no layout type, so every slice
// builds and tests on the host against fakes.
//
// It mirrors the provisioning seams in dispatcher.hpp - StagingStore, ConfigurationActivator -
// deliberately, and deliberately does not reuse them: an object transaction has its own staging
// slot, its own manifest and its own activator, so a pending layout and a pending provisioning
// transaction never evict each other. It does not include dispatcher.hpp, so dispatcher.hpp can
// include it for DispatcherConfig.

#include "obduck/usb_protocol/message_types.hpp"
#include "obduck/usb_protocol/messages.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace usb_protocol {

// obduck.ctl.ObjectType, schema/control.proto. Values are permanent.
constexpr uint32_t OBJECT_TYPE_UNSPECIFIED = 0;
constexpr uint32_t OBJECT_TYPE_SIGNAL_DICTIONARY = 1;
constexpr uint32_t OBJECT_TYPE_VEHICLE_PROFILE = 2;
constexpr uint32_t OBJECT_TYPE_DISPLAY_BUNDLE = 3;
constexpr uint32_t OBJECT_TYPE_RUN_LOG = 4;
constexpr uint32_t OBJECT_TYPE_FIRMWARE_IMAGE = 5;
constexpr uint32_t OBJECT_TYPE_ECU_PACKAGE = 6;

// obduck.usb.ObjectBootOutcome, schema/usb.proto.
constexpr uint32_t OBJECT_BOOT_OUTCOME_UNSPECIFIED = 0;
constexpr uint32_t OBJECT_BOOT_OUTCOME_NONE = 1;
constexpr uint32_t OBJECT_BOOT_OUTCOME_ACTIVE = 2;
constexpr uint32_t OBJECT_BOOT_OUTCOME_FELL_BACK = 3;
constexpr uint32_t OBJECT_BOOT_OUTCOME_REFUSED = 4;

// obduck.display.DisplayProfile, schema/display.proto. UNSPECIFIED also means "this Gauge's
// panel is not running", which refuses every display bundle (DISPLAY_UNAVAILABLE).
constexpr uint32_t DISPLAY_PROFILE_UNSPECIFIED = 0;
constexpr uint32_t DISPLAY_PROFILE_WAVESHARE_143_SH8601 = 1;
constexpr uint32_t DISPLAY_PROFILE_WAVESHARE_143_CO5300 = 2;
constexpr uint32_t DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1 = 3;
constexpr uint32_t DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2 = 4;

// The display bundle format this build understands, and the size its nanopb bounds allow.
// display_bundle static_asserts the second against obduck_display_DisplayBundleV2_size. A Gauge
// decodes one format, frozen (D-105); a format 1 bundle is refused at the format check.
constexpr uint32_t SUPPORTED_DISPLAY_BUNDLE_FORMAT = 2;
constexpr uint32_t MAX_DISPLAY_BUNDLE_BYTES = 31308;

// The chunk cap is provisioning's (docs/17 § Transaction sequence step 3).
constexpr std::size_t MAX_OBJECT_CHUNK_BYTES = MAX_PROVISION_CHUNK_BYTES;

// Bounds that match schema/usb.options and control.options.
constexpr std::size_t MAX_SUPPORTED_OBJECT_FORMATS = 4;

// DisplayObjectStatus's lists of the display values an image draws (usb.options).
constexpr std::size_t MAX_SUPPORTED_GAUGE_STYLES = 16;
constexpr std::size_t MAX_SUPPORTED_VALUE_FONTS = 32;
constexpr std::size_t MAX_SUPPORTED_DISPLAY_UNITS = 32;

// The obduck.display.GaugeStyle, ValueFont and DisplayUnit values an image draws (D-100), each
// in display.proto's order: DisplayObjectStatus.supported. A bundle naming another value is
// refused as an unknown enum value. Absent unless `present`.
struct DisplaySupport {
    bool present = false;
    uint32_t gauge_styles[MAX_SUPPORTED_GAUGE_STYLES] = {};
    std::size_t gauge_style_count = 0;
    uint32_t value_fonts[MAX_SUPPORTED_VALUE_FONTS] = {};
    std::size_t value_font_count = 0;
    uint32_t display_units[MAX_SUPPORTED_DISPLAY_UNITS] = {};
    std::size_t display_unit_count = 0;
};
constexpr std::size_t MAX_BOOT_DETAIL_CHARS = 32;

using ObjectId = pb::BoundedBytes<32>;
using BootDetail = pb::BoundedString<MAX_BOOT_DETAIL_CHARS>;

// obduck.ctl.ObjectManifest, typed. For a display bundle (docs/14 § One typed object-transfer
// protocol): object_id equals sha256, format_version is 2, target_device_id and target_hw are
// the bundle's own, and decoded_size_limit equals encoded_size because format 2 is not
// compressed.
struct ObjectManifest {
    ObjectId object_id;
    uint32_t object_type = OBJECT_TYPE_UNSPECIFIED;
    DeviceId target_device_id;
    HardwareString target_hw;
    uint32_t format_version = 0;
    uint64_t encoded_size = 0;
    uint64_t decoded_size_limit = 0;
    Sha256 sha256;
};

// An object transaction as its staging slot remembers it across a reboot, so
// GetObjectTransferStatus can name the resume point. Its manifest_sha256 is manifest.sha256,
// the declared whole-object hash, which the Console compares with its own before it resumes.
struct StagedObjectTransaction {
    TransactionId transaction_id;
    ObjectManifest manifest;
    uint32_t next_offset = 0;
};

// The inactive object staging slot, one per device and separate from provisioning's. Firmware
// backs it with the disp_stage partition (a thermometer bitmap after a record holding the
// encoded manifest); the host tests back it with memory. The active object is untouched until
// a commit succeeds (invariant 14). Staging has no expiry.
class ObjectStagingStore {
public:
    virtual ~ObjectStagingStore() = default;
    virtual std::size_t capacity() const = 0;
    // Deletes the staged bytes and the persisted transaction. False when storage failed.
    virtual bool clear() = 0;
    virtual bool write(std::size_t offset, const uint8_t* data, std::size_t length) = 0;
    virtual bool read(std::size_t offset, uint8_t* out, std::size_t length) const = 0;

    // Persists a new transaction. The previous one must be gone before this reports success;
    // the dispatcher calls it only when staging is clean, because a device never replaces a
    // pending transaction itself (D-088 has the Console abort one first).
    virtual bool open_transaction(const TransactionId& transaction_id,
                                  const ObjectManifest& manifest) = 0;

    // `next_offset` bytes are staged and durable. Called after the bytes were written.
    virtual bool record_progress(uint32_t next_offset) = 0;

    // The transaction a previous boot persisted, if one is pending. A memory store has none.
    virtual bool recover_transaction(StagedObjectTransaction& out) const = 0;
};

// What an activation decided. On a refusal the active object is unchanged; the dispatcher
// applies D-085 to staging (staged bytes that fail verification drop it).
struct ObjectActivationResult {
    bool activated = false;
    // True when the staged bytes equal the active object: OK, already_active, no slot written,
    // no restart.
    bool already_active = false;
    // On a refusal: whether the activator judged the staged object - its bytes or its size - or
    // refused on the device's state before looking at it (its type is not accepted, it holds no
    // valid configuration, its panel is not running). D-085: the dispatcher keeps staging only
    // when this is false, so the same transfer commits once the device can take it, and drops
    // it otherwise. True unless the activator says so, so a refusal that forgets to say drops
    // staging rather than keeping bytes no retry can make acceptable. The detail code never
    // decides it.
    bool bytes_examined = true;
    StatusCode status = StatusCode::OK;
    uint32_t detail_code = 0;   // DetailCode, as dispatcher.hpp numbers it
    // For the operator: the rule that refused, such as "STYLE_KIND_MISMATCH view 1 widget 2".
    // Never a value from the object. Points at storage that outlives the call.
    const char* reason = "";
};

// Judges and keeps one object type. The display-bundle implementation decodes the staged bytes,
// validates them at the install stage (docs/14 § Display bundle format 2), persists them to the
// display slot not in use and makes that slot active.
class ObjectActivator {
public:
    virtual ~ObjectActivator() = default;

    // `staging` holds exactly `length` bytes whose SHA-256 has verified against `manifest`.
    // Leaves the active object untouched unless it reports activated.
    virtual ObjectActivationResult activate(const ObjectStagingStore& staging, std::size_t length,
                                            const ObjectManifest& manifest) = 0;

    // True when the active object has this SHA-256 and size: a commit with nothing staged that
    // names it is answered OK, already_active, with no restart.
    virtual bool matches_active(const Sha256& sha256, uint64_t encoded_size) const = 0;
};

// One stored object, as GetObjectStatus reports it.
struct StoredObjectStatus {
    bool present = false;
    Sha256 sha256;
    uint64_t encoded_size = 0;
    uint32_t format_version = 0;
};

// What a device says about one object type it accepts. The dispatcher builds
// GetObjectStatusResponse from it, adding pending_transaction_id from its own staging state.
struct ObjectStatus {
    uint32_t supported_formats[MAX_SUPPORTED_OBJECT_FORMATS] = {};
    std::size_t supported_format_count = 0;
    uint32_t max_encoded_bytes = 0;
    StoredObjectStatus active;
    StoredObjectStatus previous;
    uint32_t boot_outcome = OBJECT_BOOT_OUTCOME_UNSPECIFIED;
    BootDetail boot_detail;

    // OBJECT_TYPE_DISPLAY_BUNDLE only.
    bool has_display = false;
    uint32_t display_profile = DISPLAY_PROFILE_UNSPECIFIED;
    bool dictionary_current = false;
    bool built_in_layout = false;
    DisplaySupport display_support;
};

// The device's half of the object family: which types it accepts and what it holds. Read on the
// product task. A Gauge's implementation learns the panel's profile when its display starts.
class ObjectStatusSource {
public:
    virtual ~ObjectStatusSource() = default;

    // False for a type this device does not accept: BeginObjectTransfer is refused
    // UNSUPPORTED / OBJECT_TYPE_UNSUPPORTED and GetObjectStatus answers the same.
    virtual bool accepts(uint32_t object_type) const = 0;

    // Fills `out` for an accepted type.
    virtual void object_status(uint32_t object_type, ObjectStatus& out) const = 0;
};

// IdentifyGauge (0x0023). False when no display is running: WRONG_STATE / DISPLAY_UNAVAILABLE.
// `duration_ms` is already clamped to 30000; 0 ends the pattern, and a repeat moves the deadline.
class IdentifyTarget {
public:
    virtual ~IdentifyTarget() = default;
    virtual bool identify(uint32_t duration_ms) = 0;
};

constexpr uint32_t MAX_IDENTIFY_DURATION_MS = 30000;

// Everything a dispatcher needs to serve the object family. A dispatcher without one - the Hub's
// and the Bridge's in MVP - answers all six types UNSUPPORTED / NOT_IMPLEMENTED_IN_THIS_BUILD.
// All three of staging, activator and status are required together; the dispatcher's Digest
// (dispatcher.hpp) verifies the staged bytes as it does for provisioning.
struct ObjectService {
    ObjectStagingStore* staging = nullptr;
    ObjectActivator* activator = nullptr;
    const ObjectStatusSource* status = nullptr;
    // Optional. Without one, IdentifyGauge is answered UNSUPPORTED /
    // NOT_IMPLEMENTED_IN_THIS_BUILD.
    IdentifyTarget* identify = nullptr;

    bool available() const {
        return staging != nullptr && activator != nullptr && status != nullptr;
    }
};

}  // namespace usb_protocol
}  // namespace obduck
