// The provisioning bundle validator against every rule D-068 states.
//
// Each test starts from a bundle that validates and breaks exactly one thing, then asserts the
// validator names exactly that thing. Asserting only "it failed" would pass for a validator
// that refused everything, and a validator that refuses everything provisions nothing.

#include "obduck/provisioning/bundle.hpp"

#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"
#include "pb_encode.h"

#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using obduck::provisioning::Bundle;
using obduck::provisioning::bundle_error_name;
using obduck::provisioning::BundleError;
using obduck::provisioning::BundleExpectation;
using obduck::provisioning::BundleValidation;
using obduck::provisioning::DictionaryCheck;
using obduck::provisioning::ROSTER_INDEX_NONE;
using obduck::provisioning::validate_bundle;

namespace {

constexpr uint32_t ROLE_HUB = obduck_ctl_DeviceRole_DEVICE_ROLE_HUB;
constexpr uint32_t ROLE_GAUGE = obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE;
constexpr uint32_t ROLE_BRIDGE = obduck_ctl_DeviceRole_DEVICE_ROLE_BRIDGE;
constexpr uint32_t ROLE_SERVICE_TOOL = obduck_ctl_DeviceRole_DEVICE_ROLE_SERVICE_TOOL;

const char* const HARDWARE = "waveshare-amoled-143";
const char* const DICTIONARY_TEXT = "obduck/sigdict-canonical/v1\n";

// Distinct, recognisable, non-zero identities. A test that used one pattern for everything
// could not tell "the Hub's ID" from "this Gauge's ID".
void fill(uint8_t* out, std::size_t length, uint8_t seed) {
    for (std::size_t index = 0; index < length; index = index + 1) {
        out[index] = static_cast<uint8_t>(seed + index);
    }
}

template <typename BytesField>
void set_bytes(BytesField& field, std::size_t length, uint8_t seed) {
    field.size = static_cast<pb_size_t>(length);
    fill(field.bytes, length, seed);
}

// Fixed identities every test reads from.
struct Identities {
    uint8_t project[16];
    uint8_t hub[16];
    uint8_t gauge_a[16];
    uint8_t gauge_b[16];
    uint8_t bridge[16];

    Identities() {
        fill(project, 16, 0x10);
        fill(hub, 16, 0x40);
        fill(gauge_a, 16, 0x70);
        fill(gauge_b, 16, 0xa0);
        fill(bridge, 16, 0xc0);
    }
};

const Identities IDS;

void set_common(Bundle& bundle, const uint8_t* own_id, uint32_t role) {
    bundle.format_version = 1;
    std::memcpy(bundle.project_id.bytes, IDS.project, 16);
    bundle.project_id.size = 16;
    bundle.project_revision = 3;
    std::memcpy(bundle.device_id.bytes, own_id, 16);
    bundle.device_id.size = 16;
    bundle.role = static_cast<obduck_ctl_DeviceRole>(role);
    std::strcpy(bundle.hardware, HARDWARE);
    bundle.espnow_channel = 6;
    set_bytes(bundle.broadcast_key, 32, 0x01);
    const std::size_t text_length = std::strlen(DICTIONARY_TEXT);
    std::memcpy(bundle.signal_dictionary.bytes, DICTIONARY_TEXT, text_length);
    bundle.signal_dictionary.size = static_cast<pb_size_t>(text_length);
}

Bundle gauge_bundle() {
    Bundle bundle = obduck_provisioning_ProvisioningBundle_init_zero;
    set_common(bundle, IDS.gauge_a, ROLE_GAUGE);
    std::memcpy(bundle.hub_device_id.bytes, IDS.hub, 16);
    bundle.hub_device_id.size = 16;
    set_bytes(bundle.hub_pair_root, 32, 0x21);
    bundle.logical_address = 0x20;
    return bundle;
}

void set_roster_entry(obduck_provisioning_RosterEntry& entry, const uint8_t* id, uint8_t mac_seed,
                      uint8_t root_seed, uint32_t address) {
    std::memcpy(entry.device_id.bytes, id, 16);
    entry.device_id.size = 16;
    // 0x02 in the first octet: locally administered and unicast, so a valid MAC.
    entry.factory_mac.size = 6;
    entry.factory_mac.bytes[0] = 0x02;
    fill(entry.factory_mac.bytes + 1, 5, mac_seed);
    entry.role = obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE;
    set_bytes(entry.pair_root, 32, root_seed);
    entry.logical_address = address;
}

Bundle hub_bundle() {
    Bundle bundle = obduck_provisioning_ProvisioningBundle_init_zero;
    set_common(bundle, IDS.hub, ROLE_HUB);
    bundle.roster_count = 2;
    set_roster_entry(bundle.roster[0], IDS.gauge_a, 0x30, 0x21, 0x20);
    set_roster_entry(bundle.roster[1], IDS.gauge_b, 0x60, 0x51, 0x21);
    return bundle;
}

// D-069: a Bridge's bundle is the common fields and nothing else.
Bundle bridge_bundle() {
    Bundle bundle = obduck_provisioning_ProvisioningBundle_init_zero;
    set_common(bundle, IDS.bridge, ROLE_BRIDGE);
    return bundle;
}

std::vector<uint8_t> encode(const Bundle& bundle) {
    std::vector<uint8_t> out(16384, 0);
    pb_ostream_t stream = pb_ostream_from_buffer(out.data(), out.size());
    const bool ok = pb_encode(&stream, obduck_provisioning_ProvisioningBundle_fields, &bundle);
    out.resize(ok ? stream.bytes_written : 0);
    return out;
}

BundleExpectation expect_for(const uint8_t* own_id, uint32_t role) {
    BundleExpectation expected;
    expected.device_id = own_id;
    expected.role = role;
    expected.hardware = HARDWARE;
    expected.project_id = IDS.project;
    expected.project_revision = 3;
    return expected;
}

class AcceptDictionary : public DictionaryCheck {
public:
    bool is_canonical(const uint8_t*, std::size_t) const override {
        return true;
    }
};

class RefuseDictionary : public DictionaryCheck {
public:
    bool is_canonical(const uint8_t*, std::size_t) const override {
        return false;
    }
};

// The real parser, from gauge_ui. Used read-only: nothing here changes that component.
class GaugeDictionaryCheck : public DictionaryCheck {
public:
    bool is_canonical(const uint8_t* text, std::size_t length) const override {
        obduck::gauge_ui::SignalDictionary dictionary;
        return dictionary.parse(text, length) == obduck::gauge_ui::ParseStatus::OK;
    }
};

const AcceptDictionary ACCEPT;

std::string outcome(const Bundle& bundle, const BundleExpectation& expected,
                    const DictionaryCheck& check = ACCEPT) {
    const std::vector<uint8_t> bytes = encode(bundle);
    Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
    return bundle_error_name(
        validate_bundle(bytes.data(), bytes.size(), expected, check, decoded).error);
}

std::string gauge_outcome(const Bundle& bundle) {
    return outcome(bundle, expect_for(IDS.gauge_a, ROLE_GAUGE));
}

std::string hub_outcome(const Bundle& bundle) {
    return outcome(bundle, expect_for(IDS.hub, ROLE_HUB));
}

std::string bridge_outcome(const Bundle& bundle) {
    return outcome(bundle, expect_for(IDS.bridge, ROLE_BRIDGE));
}

}  // namespace

// --- the three bundles that must be accepted ----------------------------------------------

OBDUCK_TEST(a_well_formed_gauge_bundle_is_accepted) {
    OBDUCK_CHECK_EQ(gauge_outcome(gauge_bundle()), std::string("OK"));
}

OBDUCK_TEST(a_well_formed_hub_bundle_is_accepted) {
    OBDUCK_CHECK_EQ(hub_outcome(hub_bundle()), std::string("OK"));
}

OBDUCK_TEST(a_well_formed_bridge_bundle_is_accepted) {
    OBDUCK_CHECK_EQ(bridge_outcome(bridge_bundle()), std::string("OK"));
}

OBDUCK_TEST(the_committed_dictionary_passes_the_real_canonical_parser) {
    // Every other test fakes the dictionary check. This one proves the injected interface is
    // wired to what the Gauge actually parses, with the dictionary the build actually ships.
    const std::string path =
        std::string(obduck::vectors::testvectors_directory()) + "/../generated/sigdict_canonical_v1.txt";
    std::ifstream file(path, std::ios::binary);
    OBDUCK_CHECK(file.good());
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

    Bundle bundle = gauge_bundle();
    OBDUCK_CHECK(text.size() <= sizeof(bundle.signal_dictionary.bytes));
    std::memcpy(bundle.signal_dictionary.bytes, text.data(), text.size());
    bundle.signal_dictionary.size = static_cast<pb_size_t>(text.size());

    const GaugeDictionaryCheck real_parser;
    OBDUCK_CHECK_EQ(outcome(bundle, expect_for(IDS.gauge_a, ROLE_GAUGE), real_parser),
                    std::string("OK"));
}

// --- decoding and format ------------------------------------------------------------------

OBDUCK_TEST(bytes_that_are_not_a_bundle_fail_to_decode) {
    const uint8_t garbage[] = {0xff, 0xff, 0xff, 0xff, 0xff};
    Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
    const BundleValidation result = validate_bundle(
        garbage, sizeof(garbage), expect_for(IDS.gauge_a, ROLE_GAUGE), ACCEPT, decoded);
    OBDUCK_CHECK_EQ(std::string(bundle_error_name(result.error)), std::string("DECODE_FAILED"));
}

OBDUCK_TEST(a_format_this_build_does_not_implement_is_refused) {
    Bundle bundle = gauge_bundle();
    bundle.format_version = 2;
    OBDUCK_CHECK_EQ(gauge_outcome(bundle), std::string("FORMAT_UNSUPPORTED"));
}

// --- is it for this device ----------------------------------------------------------------

OBDUCK_TEST(a_bundle_for_another_device_is_refused) {
    Bundle bundle = gauge_bundle();
    std::memcpy(bundle.device_id.bytes, IDS.gauge_b, 16);
    OBDUCK_CHECK_EQ(gauge_outcome(bundle), std::string("WRONG_DEVICE"));
}

OBDUCK_TEST(a_bundle_for_another_role_is_refused) {
    // The Hub's bundle, delivered to a Gauge claiming to be that Gauge: refused on role.
    Bundle bundle = hub_bundle();
    std::memcpy(bundle.device_id.bytes, IDS.gauge_a, 16);
    OBDUCK_CHECK_EQ(gauge_outcome(bundle), std::string("WRONG_ROLE"));
}

OBDUCK_TEST(a_bundle_for_other_hardware_is_refused) {
    Bundle bundle = gauge_bundle();
    std::strcpy(bundle.hardware, "waveshare-amoled-164");
    OBDUCK_CHECK_EQ(gauge_outcome(bundle), std::string("WRONG_HARDWARE"));
}

OBDUCK_TEST(a_bundle_disagreeing_with_its_manifest_is_refused) {
    Bundle other_project = gauge_bundle();
    fill(other_project.project_id.bytes, 16, 0xee);
    OBDUCK_CHECK_EQ(gauge_outcome(other_project), std::string("PROJECT_MISMATCH"));

    Bundle other_revision = gauge_bundle();
    other_revision.project_revision = 4;
    OBDUCK_CHECK_EQ(gauge_outcome(other_revision), std::string("REVISION_MISMATCH"));
}

OBDUCK_TEST(a_revision_below_the_active_one_is_a_rollback_and_an_equal_one_is_not) {
    BundleExpectation expected = expect_for(IDS.gauge_a, ROLE_GAUGE);
    expected.has_active = true;

    expected.active_revision = 4;
    OBDUCK_CHECK_EQ(outcome(gauge_bundle(), expected), std::string("ROLLBACK"));

    // docs/17: committing the already-active revision is idempotent, not a rollback.
    expected.active_revision = 3;
    OBDUCK_CHECK_EQ(outcome(gauge_bundle(), expected), std::string("OK"));
}

OBDUCK_TEST(a_role_this_build_does_not_provision_is_refused) {
    // A Hub, a Gauge and a receive-only Bridge (D-069) are provisioned; a service tool is not.
    Bundle bundle = bridge_bundle();
    bundle.role = static_cast<obduck_ctl_DeviceRole>(ROLE_SERVICE_TOOL);
    OBDUCK_CHECK_EQ(outcome(bundle, expect_for(IDS.bridge, ROLE_SERVICE_TOOL)),
                    std::string("ROLE_UNSUPPORTED"));

    Bundle unspecified = bridge_bundle();
    unspecified.role = obduck_ctl_DeviceRole_DEVICE_ROLE_UNSPECIFIED;
    OBDUCK_CHECK_EQ(outcome(unspecified, expect_for(IDS.bridge, 0)), std::string("ROLE_UNSUPPORTED"));
}

// --- each role carries exactly its own sections -------------------------------------------

OBDUCK_TEST(a_gauge_bundle_without_its_hub_material_is_refused) {
    Bundle no_hub = gauge_bundle();
    no_hub.hub_device_id.size = 0;
    OBDUCK_CHECK_EQ(gauge_outcome(no_hub), std::string("SECTION_MISSING"));

    Bundle no_root = gauge_bundle();
    no_root.hub_pair_root.size = 0;
    OBDUCK_CHECK_EQ(gauge_outcome(no_root), std::string("SECTION_MISSING"));
}

OBDUCK_TEST(a_gauge_bundle_carrying_a_roster_is_refused) {
    // Least privilege: a Gauge must never hold other devices' pair roots.
    Bundle bundle = gauge_bundle();
    bundle.roster_count = 1;
    set_roster_entry(bundle.roster[0], IDS.gauge_b, 0x60, 0x51, 0x21);
    OBDUCK_CHECK_EQ(gauge_outcome(bundle), std::string("SECTION_FORBIDDEN"));
}

OBDUCK_TEST(a_hub_bundle_without_a_roster_is_refused) {
    Bundle bundle = hub_bundle();
    bundle.roster_count = 0;
    OBDUCK_CHECK_EQ(hub_outcome(bundle), std::string("SECTION_MISSING"));
}

OBDUCK_TEST(a_hub_bundle_carrying_gauge_fields_is_refused) {
    Bundle with_hub_id = hub_bundle();
    std::memcpy(with_hub_id.hub_device_id.bytes, IDS.hub, 16);
    with_hub_id.hub_device_id.size = 16;
    OBDUCK_CHECK_EQ(hub_outcome(with_hub_id), std::string("SECTION_FORBIDDEN"));

    Bundle with_root = hub_bundle();
    set_bytes(with_root.hub_pair_root, 32, 0x21);
    OBDUCK_CHECK_EQ(hub_outcome(with_root), std::string("SECTION_FORBIDDEN"));
}

// D-069: no Hub ID, no pair root, no roster. A Bridge has no pairwise relationship with any
// device, so a bundle that hands it one is giving it a secret it cannot use.
OBDUCK_TEST(a_bridge_bundle_carrying_any_pairwise_material_is_refused) {
    Bundle with_roster = bridge_bundle();
    with_roster.roster_count = 1;
    set_roster_entry(with_roster.roster[0], IDS.gauge_a, 0x30, 0x21, 0x20);
    OBDUCK_CHECK_EQ(bridge_outcome(with_roster), std::string("SECTION_FORBIDDEN"));

    Bundle with_hub_id = bridge_bundle();
    std::memcpy(with_hub_id.hub_device_id.bytes, IDS.hub, 16);
    with_hub_id.hub_device_id.size = 16;
    OBDUCK_CHECK_EQ(bridge_outcome(with_hub_id), std::string("SECTION_FORBIDDEN"));

    Bundle with_root = bridge_bundle();
    set_bytes(with_root.hub_pair_root, 32, 0x21);
    OBDUCK_CHECK_EQ(bridge_outcome(with_root), std::string("SECTION_FORBIDDEN"));
}

OBDUCK_TEST(a_bridge_bundle_still_needs_every_common_field) {
    Bundle zero_key = bridge_bundle();
    std::memset(zero_key.broadcast_key.bytes, 0, 32);
    OBDUCK_CHECK_EQ(bridge_outcome(zero_key), std::string("KEY_INVALID"));

    Bundle channel = bridge_bundle();
    channel.espnow_channel = 12;
    OBDUCK_CHECK_EQ(bridge_outcome(channel), std::string("CHANNEL_INVALID"));

    Bundle no_dictionary = bridge_bundle();
    no_dictionary.signal_dictionary.size = 0;
    OBDUCK_CHECK_EQ(bridge_outcome(no_dictionary), std::string("DICTIONARY_INVALID"));
}

// --- keys, IDs and MACs -------------------------------------------------------------------

OBDUCK_TEST(a_key_of_the_wrong_length_or_all_zero_is_refused) {
    Bundle short_key = gauge_bundle();
    short_key.broadcast_key.size = 31;
    OBDUCK_CHECK_EQ(gauge_outcome(short_key), std::string("KEY_INVALID"));

    Bundle zero_key = gauge_bundle();
    std::memset(zero_key.broadcast_key.bytes, 0, 32);
    OBDUCK_CHECK_EQ(gauge_outcome(zero_key), std::string("KEY_INVALID"));

    Bundle zero_root = gauge_bundle();
    std::memset(zero_root.hub_pair_root.bytes, 0, 32);
    OBDUCK_CHECK_EQ(gauge_outcome(zero_root), std::string("KEY_INVALID"));
}

OBDUCK_TEST(a_roster_pair_root_that_is_all_zero_is_refused_and_named) {
    Bundle bundle = hub_bundle();
    std::memset(bundle.roster[1].pair_root.bytes, 0, 32);
    const std::vector<uint8_t> bytes = encode(bundle);
    Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
    const BundleValidation result = validate_bundle(
        bytes.data(), bytes.size(), expect_for(IDS.hub, ROLE_HUB), ACCEPT, decoded);
    OBDUCK_CHECK_EQ(std::string(bundle_error_name(result.error)), std::string("KEY_INVALID"));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.roster_index), 1u);
}

OBDUCK_TEST(an_id_of_the_wrong_length_or_all_zero_is_refused) {
    Bundle short_project = gauge_bundle();
    short_project.project_id.size = 15;
    OBDUCK_CHECK_EQ(gauge_outcome(short_project), std::string("ID_INVALID"));

    Bundle zero_hub = gauge_bundle();
    std::memset(zero_hub.hub_device_id.bytes, 0, 16);
    OBDUCK_CHECK_EQ(gauge_outcome(zero_hub), std::string("ID_INVALID"));
}

OBDUCK_TEST(a_gauge_that_names_itself_as_its_hub_is_refused) {
    Bundle bundle = gauge_bundle();
    std::memcpy(bundle.hub_device_id.bytes, IDS.gauge_a, 16);
    OBDUCK_CHECK_EQ(gauge_outcome(bundle), std::string("ID_CONFLICT"));
}

OBDUCK_TEST(a_roster_naming_the_hub_or_one_gauge_twice_is_refused) {
    Bundle names_hub = hub_bundle();
    std::memcpy(names_hub.roster[0].device_id.bytes, IDS.hub, 16);
    OBDUCK_CHECK_EQ(hub_outcome(names_hub), std::string("ID_CONFLICT"));

    Bundle duplicate = hub_bundle();
    std::memcpy(duplicate.roster[1].device_id.bytes, IDS.gauge_a, 16);
    const std::vector<uint8_t> bytes = encode(duplicate);
    Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
    const BundleValidation result = validate_bundle(
        bytes.data(), bytes.size(), expect_for(IDS.hub, ROLE_HUB), ACCEPT, decoded);
    OBDUCK_CHECK_EQ(std::string(bundle_error_name(result.error)), std::string("ID_CONFLICT"));
    // The second occurrence is the one named: the first was fine until the second arrived.
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.roster_index), 1u);
}

OBDUCK_TEST(a_mac_that_is_short_zero_or_a_group_address_is_refused) {
    Bundle short_mac = hub_bundle();
    short_mac.roster[0].factory_mac.size = 5;
    OBDUCK_CHECK_EQ(hub_outcome(short_mac), std::string("MAC_INVALID"));

    Bundle zero_mac = hub_bundle();
    std::memset(zero_mac.roster[0].factory_mac.bytes, 0, 6);
    OBDUCK_CHECK_EQ(hub_outcome(zero_mac), std::string("MAC_INVALID"));

    // The low bit of the first octet marks a group address. ff:ff:ff:ff:ff:ff is one of them.
    Bundle group_mac = hub_bundle();
    group_mac.roster[0].factory_mac.bytes[0] = 0x03;
    OBDUCK_CHECK_EQ(hub_outcome(group_mac), std::string("MAC_INVALID"));

    Bundle broadcast_mac = hub_bundle();
    std::memset(broadcast_mac.roster[0].factory_mac.bytes, 0xff, 6);
    OBDUCK_CHECK_EQ(hub_outcome(broadcast_mac), std::string("MAC_INVALID"));
}

OBDUCK_TEST(a_roster_entry_that_is_not_a_gauge_is_refused) {
    Bundle bundle = hub_bundle();
    bundle.roster[0].role = obduck_ctl_DeviceRole_DEVICE_ROLE_HUB;
    OBDUCK_CHECK_EQ(hub_outcome(bundle), std::string("ROSTER_ROLE_INVALID"));
}

// --- channel and dictionary ---------------------------------------------------------------

OBDUCK_TEST(the_channel_must_be_one_to_eleven_inclusive) {
    for (uint32_t channel : {0u, 12u, 14u}) {
        Bundle bundle = gauge_bundle();
        bundle.espnow_channel = channel;
        OBDUCK_CHECK_EQ(gauge_outcome(bundle), std::string("CHANNEL_INVALID"));
    }
    for (uint32_t channel : {1u, 11u}) {
        Bundle bundle = gauge_bundle();
        bundle.espnow_channel = channel;
        OBDUCK_CHECK_EQ(gauge_outcome(bundle), std::string("OK"));
    }
}

OBDUCK_TEST(an_empty_or_unparseable_dictionary_is_refused) {
    Bundle empty = gauge_bundle();
    empty.signal_dictionary.size = 0;
    OBDUCK_CHECK_EQ(gauge_outcome(empty), std::string("DICTIONARY_INVALID"));

    const RefuseDictionary refuse;
    OBDUCK_CHECK_EQ(outcome(gauge_bundle(), expect_for(IDS.gauge_a, ROLE_GAUGE), refuse),
                    std::string("DICTIONARY_INVALID"));
}

OBDUCK_TEST(the_real_parser_refuses_text_that_is_not_a_canonical_dictionary) {
    Bundle bundle = gauge_bundle();
    const char* not_canonical = "hello\n";
    std::memcpy(bundle.signal_dictionary.bytes, not_canonical, std::strlen(not_canonical));
    bundle.signal_dictionary.size = static_cast<pb_size_t>(std::strlen(not_canonical));
    const GaugeDictionaryCheck real_parser;
    OBDUCK_CHECK_EQ(outcome(bundle, expect_for(IDS.gauge_a, ROLE_GAUGE), real_parser),
                    std::string("DICTIONARY_INVALID"));
}

// --- the result shape ---------------------------------------------------------------------

OBDUCK_TEST(an_error_that_is_not_about_a_roster_entry_names_no_entry) {
    Bundle bundle = gauge_bundle();
    bundle.espnow_channel = 0;
    const std::vector<uint8_t> bytes = encode(bundle);
    Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
    const BundleValidation result = validate_bundle(
        bytes.data(), bytes.size(), expect_for(IDS.gauge_a, ROLE_GAUGE), ACCEPT, decoded);
    OBDUCK_CHECK(!result.ok());
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.roster_index),
                    static_cast<unsigned>(ROSTER_INDEX_NONE));
}

// --- D-084: logical addresses -------------------------------------------------------------

OBDUCK_TEST(a_gauge_carries_its_own_address_from_0x20_to_0x3f) {
    for (uint32_t address : {0x20u, 0x2Au, 0x3Fu}) {
        Bundle bundle = gauge_bundle();
        bundle.logical_address = address;
        OBDUCK_CHECK_EQ(gauge_outcome(bundle), std::string("OK"));
    }
    for (uint32_t address : {0x00u, 0x01u, 0x10u, 0x1Fu, 0x40u, 0xFFu, 0x120u}) {
        Bundle bundle = gauge_bundle();
        bundle.logical_address = address;
        OBDUCK_CHECK_EQ(gauge_outcome(bundle) + " " + std::to_string(address),
                        std::string("ADDRESS_INVALID ") + std::to_string(address));
    }
}

OBDUCK_TEST(every_roster_entry_carries_a_gauge_address_and_the_bad_one_is_named) {
    for (uint32_t address : {0x00u, 0x01u, 0x1Fu, 0x40u}) {
        Bundle bundle = hub_bundle();
        bundle.roster[1].logical_address = address;
        const std::vector<uint8_t> bytes = encode(bundle);
        Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
        const BundleValidation result = validate_bundle(
            bytes.data(), bytes.size(), expect_for(IDS.hub, ROLE_HUB), ACCEPT, decoded);
        OBDUCK_CHECK_EQ(std::string(bundle_error_name(result.error)), std::string("ADDRESS_INVALID"));
        OBDUCK_CHECK_EQ(static_cast<unsigned>(result.roster_index), 1u);
    }
}

OBDUCK_TEST(a_roster_naming_one_address_twice_names_the_second) {
    Bundle bundle = hub_bundle();
    bundle.roster_count = 3;
    uint8_t gauge_c[16];
    fill(gauge_c, 16, 0xd0);
    set_roster_entry(bundle.roster[2], gauge_c, 0x90, 0x81, 0x20);
    const std::vector<uint8_t> bytes = encode(bundle);
    Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
    const BundleValidation result = validate_bundle(
        bytes.data(), bytes.size(), expect_for(IDS.hub, ROLE_HUB), ACCEPT, decoded);
    OBDUCK_CHECK_EQ(std::string(bundle_error_name(result.error)), std::string("ADDRESS_CONFLICT"));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.roster_index), 2u);

    bundle.roster[2].logical_address = 0x22;
    OBDUCK_CHECK_EQ(hub_outcome(bundle), std::string("OK"));
}

OBDUCK_TEST(a_roster_naming_one_factory_mac_twice_names_the_second) {
    // D-086. The Hub installs each entry as the link's native peer at its factory MAC, and the
    // link holds one peer per MAC: a second entry at the same MAC would take over the first's.
    Bundle bundle = hub_bundle();
    bundle.roster_count = 3;
    uint8_t gauge_c[16];
    fill(gauge_c, 16, 0xd0);
    set_roster_entry(bundle.roster[2], gauge_c, 0x60, 0x81, 0x22);
    const std::vector<uint8_t> bytes = encode(bundle);
    Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
    const BundleValidation result = validate_bundle(
        bytes.data(), bytes.size(), expect_for(IDS.hub, ROLE_HUB), ACCEPT, decoded);
    OBDUCK_CHECK_EQ(std::string(bundle_error_name(result.error)), std::string("MAC_CONFLICT"));
    OBDUCK_CHECK_EQ(static_cast<unsigned>(result.roster_index), 2u);

    // One octet apart is another MAC.
    bundle.roster[2].factory_mac.bytes[5] = static_cast<uint8_t>(bundle.roster[2].factory_mac.bytes[5] ^ 0x01);
    OBDUCK_CHECK_EQ(hub_outcome(bundle), std::string("OK"));
}

OBDUCK_TEST(a_hub_or_a_bridge_carrying_an_address_of_its_own_is_refused) {
    Bundle hub = hub_bundle();
    hub.logical_address = 0x01;
    OBDUCK_CHECK_EQ(hub_outcome(hub), std::string("ADDRESS_INVALID"));
    hub.logical_address = 0x20;
    OBDUCK_CHECK_EQ(hub_outcome(hub), std::string("ADDRESS_INVALID"));
    Bundle bridge = bridge_bundle();
    bridge.logical_address = 0x10;
    OBDUCK_CHECK_EQ(bridge_outcome(bridge), std::string("ADDRESS_INVALID"));
}

OBDUCK_TEST(every_error_has_a_name) {
    for (unsigned value = 0; value <= static_cast<unsigned>(BundleError::WRONG_PROJECT);
         value = value + 1) {
        const std::string name = bundle_error_name(static_cast<BundleError>(value));
        OBDUCK_CHECK(!name.empty());
        OBDUCK_CHECK(name != "UNKNOWN");
    }
}

// --- the committed vector, shared with the Console ----------------------------------------
//
// schema/testvectors/provisioning_bundle_v1.json holds bytes produced by protoc, not by
// either endpoint. The firmware must accept every case and refuse every rejected case with
// the error it names. The Console's builder must reproduce the accepted bytes exactly, which
// together prove that what the Console builds is what the device accepts.

namespace {

std::vector<uint8_t> bytes_of(const obduck::vectors::JsonValue& hex) {
    return obduck::vectors::require_bytes_from_hex(hex.as_string());
}

struct VectorExpectation {
    std::vector<uint8_t> device_id;
    std::vector<uint8_t> project_id;
    std::string hardware;
    BundleExpectation expected;
};

void load_expectation(const obduck::vectors::JsonValue& entry, VectorExpectation& out) {
    const obduck::vectors::JsonValue& expect = entry.at("expect");
    out.device_id = bytes_of(expect.at("device_id_hex"));
    out.project_id = bytes_of(expect.at("project_id_hex"));
    out.hardware = expect.at("hardware").as_string();
    out.expected.device_id = out.device_id.data();
    out.expected.role = static_cast<uint32_t>(expect.at("role").as_uint64());
    out.expected.hardware = out.hardware.c_str();
    out.expected.project_id = out.project_id.data();
    out.expected.project_revision = static_cast<uint32_t>(expect.at("project_revision").as_uint64());
}

}  // namespace

OBDUCK_TEST(every_accepted_bundle_in_the_shared_vector_validates) {
    const obduck::vectors::JsonValue cases =
        obduck::vectors::load_vector("provisioning_bundle_v1.json").at("cases");
    OBDUCK_CHECK(cases.size() > 0);
    for (std::size_t index = 0; index < cases.size(); index = index + 1) {
        const obduck::vectors::JsonValue& entry = cases.at(index);
        VectorExpectation expectation;
        load_expectation(entry, expectation);
        const std::vector<uint8_t> encoded = bytes_of(entry.at("encoded_hex"));
        Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
        const BundleValidation result =
            validate_bundle(encoded.data(), encoded.size(), expectation.expected, ACCEPT, decoded);
        OBDUCK_CHECK_EQ(entry.at("name").as_string() + " " + bundle_error_name(result.error),
                        entry.at("name").as_string() + " OK");
    }
}

OBDUCK_TEST(every_rejected_bundle_in_the_shared_vector_fails_with_the_error_it_names) {
    const obduck::vectors::JsonValue rejected =
        obduck::vectors::load_vector("provisioning_bundle_v1.json").at("rejected");
    OBDUCK_CHECK(rejected.size() > 0);
    for (std::size_t index = 0; index < rejected.size(); index = index + 1) {
        const obduck::vectors::JsonValue& entry = rejected.at(index);
        const std::string name = entry.at("name").as_string();
        VectorExpectation expectation;
        load_expectation(entry, expectation);
        const std::vector<uint8_t> encoded = bytes_of(entry.at("encoded_hex"));
        Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
        const BundleValidation result =
            validate_bundle(encoded.data(), encoded.size(), expectation.expected, ACCEPT, decoded);
        OBDUCK_CHECK_EQ(name + " " + bundle_error_name(result.error),
                        name + " " + entry.at("error").as_string());
        if (entry.has("roster_index")) {
            OBDUCK_CHECK_EQ(name + " entry " + std::to_string(result.roster_index),
                            name + " entry " + std::to_string(entry.at("roster_index").as_uint64()));
        }
    }
}
