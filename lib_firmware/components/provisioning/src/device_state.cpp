// The configuration half of a device's identity at boot.

#include "obduck/provisioning/device_state.hpp"

#include "obduck/crypto/crypto.hpp"

#include "pb_decode.h"

#include <cstring>

namespace obduck {
namespace provisioning {
namespace {

bool is_stable_id(const uint8_t* id) {
    uint8_t accumulated = 0;
    for (std::size_t index = 0; index < STABLE_ID_BYTES; index = index + 1) {
        accumulated = static_cast<uint8_t>(accumulated | id[index]);
    }
    return accumulated != 0;
}

}  // namespace

bool load_active_configuration(const ConfigStore& store, const DictionaryCheck& dictionary,
                               const DeviceIdentity& identity, uint8_t* buffer,
                               std::size_t buffer_bytes, Bundle& decoded,
                               usb_protocol::DeviceState& state) {
    if (!store.has_active()) {
        return false;  // a factory device: nothing to report, and nothing wrong
    }
    const std::size_t length = store.active_length();
    if (buffer == nullptr || length > buffer_bytes || !store.read_active(buffer, buffer_bytes)) {
        // The store says a whole configuration is there and this device cannot read it.
        state.storage_fault = true;
        return false;
    }

    // Decoded once to learn the bundle's own identity, so that the rule "this bundle is for
    // this device" can be evaluated against the bundle itself. A device that holds a
    // configuration is whatever that configuration says it is: its stable ID was assigned by
    // the commit that wrote it.
    decoded = obduck_provisioning_ProvisioningBundle_init_zero;
    pb_istream_t stream = pb_istream_from_buffer(buffer, length);
    if (!pb_decode(&stream, obduck_provisioning_ProvisioningBundle_fields, &decoded)) {
        state.configuration_fault = true;
        return false;
    }

    // Copies, because validate_bundle rewrites `decoded`.
    uint8_t device_id[STABLE_ID_BYTES] = {};
    uint8_t project_id[STABLE_ID_BYTES] = {};
    if (decoded.device_id.size == STABLE_ID_BYTES) {
        std::memcpy(device_id, decoded.device_id.bytes, STABLE_ID_BYTES);
    }
    if (decoded.project_id.size == STABLE_ID_BYTES) {
        std::memcpy(project_id, decoded.project_id.bytes, STABLE_ID_BYTES);
    }

    BundleExpectation expected;
    expected.device_id = device_id;
    expected.role = identity.role;
    expected.hardware = identity.hardware;
    expected.project_id = project_id;
    expected.project_revision = decoded.project_revision;
    expected.has_active = false;  // this bundle is the active one; rollback is meaningless

    const BundleValidation validation =
        validate_bundle(buffer, length, expected, dictionary, decoded);
    if (!validation.ok()) {
        // It does not run. Its stored IDs and revision stay, so the device is still that
        // project's and is reprovisioned only within it (D-086).
        state.configuration_fault = true;
        if (is_stable_id(device_id) && is_stable_id(project_id)) {
            state.device_id.assign(device_id, STABLE_ID_BYTES);
            state.project_id.assign(project_id, STABLE_ID_BYTES);
            state.project_revision = expected.project_revision;
        }
        return false;
    }

    state.device_id.assign(decoded.device_id.bytes, STABLE_ID_BYTES);
    state.project_id.assign(decoded.project_id.bytes, STABLE_ID_BYTES);
    state.project_revision = decoded.project_revision;

    // What a repeat commit of this bundle names: its digest and length, so the dispatcher can
    // answer it as already active although this boot did not commit it (docs/17).
    crypto::Sha256Digest bundle_digest{};
    crypto::sha256(buffer, length, bundle_digest);
    state.active_bundle_sha256.assign(bundle_digest.data(), bundle_digest.size());
    state.active_bundle_bytes = length;

    // A device computes the dictionary's identity from the bytes it holds and never trusts a
    // declared hash (docs/17 § Bundle contents).
    crypto::Sha256Digest digest{};
    crypto::sha256(decoded.signal_dictionary.bytes, decoded.signal_dictionary.size, digest);
    state.dictionary_sha256.assign(digest.data(), digest.size());
    return true;
}

}  // namespace provisioning
}  // namespace obduck
