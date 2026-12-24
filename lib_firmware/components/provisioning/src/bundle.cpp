// D-068's rules, in the order a device should refuse on them.
//
// The order is deliberate. Cheap structural checks run before the one expensive one, the
// dictionary parse. Identity runs before content, so a bundle addressed to another device is
// named as that and not as whatever else happens to be wrong with it. Within the roster, each
// entry is checked completely before the next, so an error names one entry and one reason.

#include "obduck/provisioning/bundle.hpp"

#include "pb_decode.h"

#include <cstring>
#include <type_traits>

namespace obduck {
namespace provisioning {
namespace {

constexpr uint32_t ROLE_HUB = obduck_ctl_DeviceRole_DEVICE_ROLE_HUB;
constexpr uint32_t ROLE_GAUGE = obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE;
constexpr uint32_t ROLE_BRIDGE = obduck_ctl_DeviceRole_DEVICE_ROLE_BRIDGE;

// A MAC whose first octet has its low bit set is a group address, which includes broadcast.
constexpr uint8_t MAC_GROUP_BIT = 0x01u;

const uint8_t EMPTY_INPUT[1] = {0};

// D-084: a Gauge's logical address, assigned by the Console from 0x20 (docs/11's device C
// class, 0x20 to 0x3F).
constexpr uint32_t GAUGE_ADDRESS_MIN = 0x20;
constexpr uint32_t GAUGE_ADDRESS_MAX = 0x3F;

bool is_gauge_address(uint32_t address) {
    return address >= GAUGE_ADDRESS_MIN && address <= GAUGE_ADDRESS_MAX;
}

// The number a role arrived with. nanopb stores whatever number the wire carried, and in C++
// loading a number outside a C enum's range through the enum type is undefined behaviour, so the
// field is read as the integer its storage holds (as usb_protocol's messages.cpp does).
template <typename Enum>
uint32_t enum_number(const Enum& field) {
    typename std::underlying_type<Enum>::type number = 0;
    static_assert(sizeof(number) == sizeof(field), "an enum is stored as its underlying type");
    std::memcpy(&number, &field, sizeof(number));
    return static_cast<uint32_t>(number);
}

bool all_zero(const uint8_t* bytes, std::size_t length) {
    uint8_t accumulated = 0;
    for (std::size_t index = 0; index < length; index = index + 1) {
        accumulated = static_cast<uint8_t>(accumulated | bytes[index]);
    }
    return accumulated == 0;
}

template <typename BytesField>
bool is_key(const BytesField& field) {
    return field.size == KEY_BYTES && !all_zero(field.bytes, KEY_BYTES);
}

template <typename BytesField>
bool is_id(const BytesField& field) {
    return field.size == STABLE_ID_BYTES && !all_zero(field.bytes, STABLE_ID_BYTES);
}

template <typename BytesField>
bool same_id(const BytesField& field, const uint8_t* other) {
    return other != nullptr && field.size == STABLE_ID_BYTES &&
           std::memcmp(field.bytes, other, STABLE_ID_BYTES) == 0;
}

template <typename First, typename Second>
bool same_id_fields(const First& first, const Second& second) {
    return first.size == STABLE_ID_BYTES && second.size == STABLE_ID_BYTES &&
           std::memcmp(first.bytes, second.bytes, STABLE_ID_BYTES) == 0;
}

template <typename BytesField>
bool is_unicast_mac(const BytesField& field) {
    return field.size == MAC_BYTES && !all_zero(field.bytes, MAC_BYTES) &&
           (field.bytes[0] & MAC_GROUP_BIT) == 0;
}

BundleValidation refuse(BundleError error, uint8_t roster_index = ROSTER_INDEX_NONE) {
    BundleValidation result;
    result.error = error;
    result.roster_index = roster_index;
    return result;
}

BundleValidation check_gauge_material(const Bundle& bundle) {
    if (!is_id(bundle.hub_device_id)) {
        return refuse(BundleError::ID_INVALID);
    }
    // A Gauge that names itself as its Hub would derive keys for an edge that does not exist.
    if (same_id_fields(bundle.hub_device_id, bundle.device_id)) {
        return refuse(BundleError::ID_CONFLICT);
    }
    if (!is_key(bundle.hub_pair_root)) {
        return refuse(BundleError::KEY_INVALID);
    }
    // Its own address, the one its roster entry on the Hub carries (D-084).
    if (!is_gauge_address(bundle.logical_address)) {
        return refuse(BundleError::ADDRESS_INVALID);
    }
    return {};
}

BundleValidation check_roster(const Bundle& bundle) {
    for (pb_size_t index = 0; index < bundle.roster_count; index = index + 1) {
        const obduck_provisioning_RosterEntry& entry = bundle.roster[index];
        const uint8_t position = static_cast<uint8_t>(index);

        if (!is_id(entry.device_id)) {
            return refuse(BundleError::ID_INVALID, position);
        }
        if (same_id_fields(entry.device_id, bundle.device_id)) {
            return refuse(BundleError::ID_CONFLICT, position);
        }
        // Name the second occurrence: the first entry was valid until the second arrived.
        for (pb_size_t earlier = 0; earlier < index; earlier = earlier + 1) {
            if (same_id_fields(entry.device_id, bundle.roster[earlier].device_id)) {
                return refuse(BundleError::ID_CONFLICT, position);
            }
        }
        if (!is_unicast_mac(entry.factory_mac)) {
            return refuse(BundleError::MAC_INVALID, position);
        }
        // D-086: the Hub installs each entry as the link's native peer at this MAC, one peer per
        // MAC. The second occurrence is named, as for a repeated ID.
        for (pb_size_t earlier = 0; earlier < index; earlier = earlier + 1) {
            if (std::memcmp(entry.factory_mac.bytes, bundle.roster[earlier].factory_mac.bytes,
                            MAC_BYTES) == 0) {
                return refuse(BundleError::MAC_CONFLICT, position);
            }
        }
        if (enum_number(entry.role) != ROLE_GAUGE) {
            return refuse(BundleError::ROSTER_ROLE_INVALID, position);
        }
        if (!is_key(entry.pair_root)) {
            return refuse(BundleError::KEY_INVALID, position);
        }
        // D-084: the address the Hub's frames to this Gauge carry, and the key its replay
        // windows are kept under, so it is a Gauge's and no two entries share it. The second
        // occurrence is named, as for a repeated ID.
        if (!is_gauge_address(entry.logical_address)) {
            return refuse(BundleError::ADDRESS_INVALID, position);
        }
        for (pb_size_t earlier = 0; earlier < index; earlier = earlier + 1) {
            if (entry.logical_address == bundle.roster[earlier].logical_address) {
                return refuse(BundleError::ADDRESS_CONFLICT, position);
            }
        }
    }
    return {};
}

}  // namespace

const char* bundle_error_name(BundleError error) {
    switch (error) {
        case BundleError::OK: return "OK";
        case BundleError::DECODE_FAILED: return "DECODE_FAILED";
        case BundleError::FORMAT_UNSUPPORTED: return "FORMAT_UNSUPPORTED";
        case BundleError::WRONG_DEVICE: return "WRONG_DEVICE";
        case BundleError::WRONG_ROLE: return "WRONG_ROLE";
        case BundleError::WRONG_HARDWARE: return "WRONG_HARDWARE";
        case BundleError::PROJECT_MISMATCH: return "PROJECT_MISMATCH";
        case BundleError::REVISION_MISMATCH: return "REVISION_MISMATCH";
        case BundleError::ROLLBACK: return "ROLLBACK";
        case BundleError::ROLE_UNSUPPORTED: return "ROLE_UNSUPPORTED";
        case BundleError::SECTION_MISSING: return "SECTION_MISSING";
        case BundleError::SECTION_FORBIDDEN: return "SECTION_FORBIDDEN";
        case BundleError::KEY_INVALID: return "KEY_INVALID";
        case BundleError::ID_INVALID: return "ID_INVALID";
        case BundleError::ID_CONFLICT: return "ID_CONFLICT";
        case BundleError::MAC_INVALID: return "MAC_INVALID";
        case BundleError::ROSTER_ROLE_INVALID: return "ROSTER_ROLE_INVALID";
        case BundleError::CHANNEL_INVALID: return "CHANNEL_INVALID";
        case BundleError::DICTIONARY_INVALID: return "DICTIONARY_INVALID";
        case BundleError::ADDRESS_INVALID: return "ADDRESS_INVALID";
        case BundleError::ADDRESS_CONFLICT: return "ADDRESS_CONFLICT";
        case BundleError::MAC_CONFLICT: return "MAC_CONFLICT";
        case BundleError::WRONG_PROJECT: return "WRONG_PROJECT";
    }
    return "UNKNOWN";
}

BundleValidation validate_bundle(const uint8_t* data, std::size_t length,
                                 const BundleExpectation& expected,
                                 const DictionaryCheck& dictionary, Bundle& bundle_out) {
    bundle_out = obduck_provisioning_ProvisioningBundle_init_zero;

    // 1. Within the bounds in provisioning.options, or nothing.
    if (data == nullptr && length != 0) {
        return refuse(BundleError::DECODE_FAILED);
    }
    pb_istream_t stream = pb_istream_from_buffer(data == nullptr ? EMPTY_INPUT : data, length);
    if (!pb_decode(&stream, obduck_provisioning_ProvisioningBundle_fields, &bundle_out)) {
        return refuse(BundleError::DECODE_FAILED);
    }
    const Bundle& bundle = bundle_out;

    // 2. A format this build implements.
    if (bundle.format_version != BUNDLE_FORMAT_VERSION) {
        return refuse(BundleError::FORMAT_UNSUPPORTED);
    }

    // 3. The identities about to be compared are well formed. Checked before comparison so a
    //    15-byte project ID is named as malformed, not as another project's.
    if (!is_id(bundle.device_id) || !is_id(bundle.project_id)) {
        return refuse(BundleError::ID_INVALID);
    }

    // 4. Addressed to this device. A null expectation never matches: fail closed.
    if (!same_id(bundle.device_id, expected.device_id)) {
        return refuse(BundleError::WRONG_DEVICE);
    }
    if (enum_number(bundle.role) != expected.role) {
        return refuse(BundleError::WRONG_ROLE);
    }
    if (expected.hardware == nullptr || std::strcmp(bundle.hardware, expected.hardware) != 0) {
        return refuse(BundleError::WRONG_HARDWARE);
    }

    // 5. Agrees with the manifest, stays in the project the device holds (D-086), and is not
    //    older than what is running.
    if (!same_id(bundle.project_id, expected.project_id)) {
        return refuse(BundleError::PROJECT_MISMATCH);
    }
    if (expected.active_project_id != nullptr &&
        !same_id(bundle.project_id, expected.active_project_id)) {
        return refuse(BundleError::WRONG_PROJECT);
    }
    if (bundle.project_revision != expected.project_revision) {
        return refuse(BundleError::REVISION_MISMATCH);
    }
    if (expected.has_active && bundle.project_revision < expected.active_revision) {
        return refuse(BundleError::ROLLBACK);
    }

    // 6. A role this build provisions: a Hub, a Gauge, and the receive-only Bridge (D-069).
    const uint32_t role = enum_number(bundle.role);
    if (role != ROLE_HUB && role != ROLE_GAUGE && role != ROLE_BRIDGE) {
        return refuse(BundleError::ROLE_UNSUPPORTED);
    }

    // 7. Exactly the role's sections. Least privilege: a Gauge's bundle holding a roster
    //    would put other devices' pair roots on a device that has no use for them, and a
    //    Bridge has no pairwise relationship at all, so it holds neither (D-069).
    const bool has_hub_material = bundle.hub_device_id.size != 0 || bundle.hub_pair_root.size != 0;
    if (role == ROLE_GAUGE) {
        if (bundle.hub_device_id.size == 0 || bundle.hub_pair_root.size == 0) {
            return refuse(BundleError::SECTION_MISSING);
        }
        if (bundle.roster_count != 0) {
            return refuse(BundleError::SECTION_FORBIDDEN);
        }
    } else if (role == ROLE_HUB) {
        if (has_hub_material) {
            return refuse(BundleError::SECTION_FORBIDDEN);
        }
        if (bundle.roster_count == 0) {
            return refuse(BundleError::SECTION_MISSING);
        }
    } else {
        if (has_hub_material || bundle.roster_count != 0) {
            return refuse(BundleError::SECTION_FORBIDDEN);
        }
    }

    // 8. The key every device uses.
    if (!is_key(bundle.broadcast_key)) {
        return refuse(BundleError::KEY_INVALID);
    }

    // 9. The role's own material. A Bridge has none beyond the common fields. Only a Gauge
    //    carries its own logical address: the Hub's is fixed at 0x01, and a Bridge has none
    //    (D-084), so either carries 0.
    if (role != ROLE_GAUGE && bundle.logical_address != 0) {
        return refuse(BundleError::ADDRESS_INVALID);
    }
    if (role != ROLE_BRIDGE) {
        const BundleValidation material =
            role == ROLE_GAUGE ? check_gauge_material(bundle) : check_roster(bundle);
        if (!material.ok()) {
            return material;
        }
    }

    // 10. A channel usable in every deployment region.
    if (bundle.espnow_channel < ESPNOW_CHANNEL_MIN || bundle.espnow_channel > ESPNOW_CHANNEL_MAX) {
        return refuse(BundleError::CHANNEL_INVALID);
    }

    // 11. Last, because it is the one expensive check.
    if (bundle.signal_dictionary.size == 0 ||
        !dictionary.is_canonical(bundle.signal_dictionary.bytes, bundle.signal_dictionary.size)) {
        return refuse(BundleError::DICTIONARY_INVALID);
    }

    return {};
}

}  // namespace provisioning
}  // namespace obduck
