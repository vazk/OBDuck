#include "obduck/provisioning/usb_activator.hpp"

#include "pb_decode.h"

#include <cstdio>
#include <cstring>

namespace obduck {
namespace provisioning {
namespace {

using usb_protocol::DetailCode;
using usb_protocol::StatusCode;

struct Mapping {
    StatusCode status;
    DetailCode detail;
};

// Reuse a registry code wherever one already says the same thing, so a Console that handles
// BeginProvision's refusals handles these without new cases.
Mapping map_bundle_error(BundleError error) {
    switch (error) {
        case BundleError::DECODE_FAILED:
            return {StatusCode::INVALID_ARGUMENT, DetailCode::MALFORMED_PAYLOAD};
        case BundleError::FORMAT_UNSUPPORTED:
            return {StatusCode::UNSUPPORTED, DetailCode::UNSUPPORTED_BUNDLE_FORMAT};
        case BundleError::WRONG_DEVICE:
        case BundleError::WRONG_PROJECT:
        case BundleError::WRONG_ROLE:
        case BundleError::WRONG_HARDWARE:
        case BundleError::ROLE_UNSUPPORTED:
            return {StatusCode::INVALID_ARGUMENT, DetailCode::WRONG_TARGET};
        case BundleError::ROLLBACK:
            return {StatusCode::WRONG_STATE, DetailCode::ROLLBACK_REVISION};
        default:
            return {StatusCode::INVALID_ARGUMENT, DetailCode::BUNDLE_CONTENT_INVALID};
    }
}

}  // namespace

UsbBundleActivator::UsbBundleActivator(ConfigStore& store, const DictionaryCheck& dictionary,
                                       const DeviceIdentity& identity, uint8_t* bundle_buffer,
                                       std::size_t bundle_buffer_bytes, Bundle& decoded)
    : store_(store),
      dictionary_(dictionary),
      identity_(identity),
      buffer_(bundle_buffer),
      buffer_bytes_(bundle_buffer == nullptr ? 0 : bundle_buffer_bytes),
      decoded_(decoded) {}

usb_protocol::ActivationResult UsbBundleActivator::refuse(StatusCode status, DetailCode detail,
                                                          const char* rule,
                                                          uint8_t roster_index) {
    if (roster_index == ROSTER_INDEX_NONE) {
        std::snprintf(reason_, sizeof(reason_), "%s", rule);
    } else {
        std::snprintf(reason_, sizeof(reason_), "%s at roster entry %u", rule,
                      static_cast<unsigned>(roster_index));
    }
    usb_protocol::ActivationResult result;
    result.activated = false;
    result.status = status;
    result.detail_code = static_cast<uint32_t>(detail);
    result.reason = reason_;
    return result;
}

bool UsbBundleActivator::read_active_project(uint8_t* project_out) {
    // Decoded, never validated: a configuration that no longer validates still names the
    // project the device belongs to (D-086). One the device cannot read names none.
    const std::size_t length = store_.active_length();
    if (!store_.has_active() || length > buffer_bytes_ ||
        !store_.read_active(buffer_, buffer_bytes_)) {
        return false;
    }
    decoded_ = obduck_provisioning_ProvisioningBundle_init_zero;
    pb_istream_t stream = pb_istream_from_buffer(buffer_, length);
    if (!pb_decode(&stream, obduck_provisioning_ProvisioningBundle_fields, &decoded_) ||
        decoded_.project_id.size != STABLE_ID_BYTES) {
        return false;
    }
    std::memcpy(project_out, decoded_.project_id.bytes, STABLE_ID_BYTES);
    return true;
}

usb_protocol::ActivationResult UsbBundleActivator::activate(
    const usb_protocol::StagingStore& staging, std::size_t length,
    const usb_protocol::BundleManifest& manifest) {
    // BeginProvision bounded the size by the staging slot. The decode buffer is a separate
    // limit, and a device whose buffer is smaller than its slot must refuse, not overrun.
    if (length > buffer_bytes_) {
        return refuse(StatusCode::OUT_OF_SPACE, DetailCode::BUNDLE_TOO_LARGE, "BUNDLE_TOO_LARGE");
    }
    // Before the staged bytes are read, because both use the one buffer. BeginProvision checked
    // the manifest against the boot's state; this is the store's own word, at commit.
    uint8_t active_project[STABLE_ID_BYTES] = {};
    const bool has_active_project = read_active_project(active_project);
    if (length != 0 && !staging.read(0, buffer_, length)) {
        // Nothing examined the bytes, as when the dispatcher's read failed during the hash:
        // the dispatcher keeps staging (D-099).
        usb_protocol::ActivationResult result =
            refuse(StatusCode::INTERNAL_ERROR, DetailCode::NONE, "STAGING_READ_FAILED");
        result.bytes_examined = false;
        return result;
    }
    if (manifest.target_device_id.length() != STABLE_ID_BYTES ||
        manifest.project_id.length() != STABLE_ID_BYTES) {
        return refuse(StatusCode::INVALID_ARGUMENT, DetailCode::INVALID_IDENTIFIER,
                      "MANIFEST_ID_INVALID");
    }

    BundleExpectation expected;
    expected.device_id = manifest.target_device_id.data();
    expected.role = identity_.role;
    expected.hardware = identity_.hardware;
    expected.project_id = manifest.project_id.data();
    expected.project_revision = manifest.project_revision;
    expected.has_active = store_.has_active();
    expected.active_revision = store_.active_revision();
    expected.active_project_id = has_active_project ? active_project : nullptr;

    const BundleValidation validation =
        validate_bundle(buffer_, length, expected, dictionary_, decoded_);
    if (!validation.ok()) {
        const Mapping mapping = map_bundle_error(validation.error);
        return refuse(mapping.status, mapping.detail, bundle_error_name(validation.error),
                      validation.roster_index);
    }

    // Persisted before the dispatcher is told anything, so "activated" means it survives a
    // reboot and not merely that it passed validation.
    const StoreError stored = store_.commit(buffer_, length, manifest.project_revision);
    if (stored != StoreError::OK) {
        return refuse(StatusCode::INTERNAL_ERROR, DetailCode::CONFIGURATION_STORE_FAILED,
                      store_error_name(stored));
    }

    usb_protocol::ActivationResult result;
    result.activated = true;
    return result;
}

}  // namespace provisioning
}  // namespace obduck
