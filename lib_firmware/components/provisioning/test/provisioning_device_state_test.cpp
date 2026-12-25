// What a device reports about itself before and after provisioning.

#include "obduck/provisioning/device_state.hpp"

#include "obduck/provisioning/buffered_digest.hpp"

#include "obduck_test.hpp"
#include "provisioning_test_support.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

using namespace obduck::provisioning;
using namespace obduck::provisioning::test_support;
using namespace obduck::usb_protocol;

namespace {

constexpr std::size_t SLOT_BYTES_HERE = 12288;

struct Rig {
    PowerBudget power;
    SimFlash slot_flash{2 * SLOT_BYTES_HERE, power};
    SimSlots slots{slot_flash};
    std::vector<uint8_t> work = std::vector<uint8_t>(SLOT_BYTES_HERE, 0);
    ConfigStore store{slots, work.data(), work.size()};
    GaugeDictionaryCheck dictionary;
    std::vector<uint8_t> buffer = std::vector<uint8_t>(9000, 0);
    std::unique_ptr<Bundle> decoded{new Bundle()};

    Rig() {
        store.recover();
    }

    DeviceState load() {
        DeviceState state;
        state.kind = DEVICE_ROLE_GAUGE;
        state.hardware_revision.assign(GAUGE_HARDWARE);
        state.firmware_version.assign("t");
        const uint8_t mac[6] = {0x02, 0xDF, 0xA1, 0x01, 0x02, 0x03};
        state.factory_wifi_mac.assign(mac, 6);
        loaded = load_active_configuration(store, dictionary, gauge_identity(), buffer.data(),
                                           buffer.size(), *decoded, state);
        return state;
    }

    bool loaded = false;
};

Exchange ask_hello(Dispatcher& dispatcher) {
    HelloRequest hello;
    hello.console_protocol_major = PROTOCOL_MAJOR;
    hello.console_version.assign("t");
    std::vector<uint8_t> payload(MAX_HELLO_REQUEST_ENCODED, 0);
    std::size_t length = 0;
    encode_hello_request(hello, payload.data(), payload.size(), length);
    payload.resize(length);
    return exchange_record(dispatcher, MessageType::HELLO, 1, payload);
}

// A dispatcher reporting `state`, for reading back what Hello says to a Console.
HelloResponse hello_for(const DeviceState& state) {
    DispatcherConfig config;
    config.device = state;
    Dispatcher dispatcher(config);
    const Exchange answered = ask_hello(dispatcher);
    // A decode failure leaves the zero state, which every caller's checks then fail on.
    HelloResponse response;
    decode_hello_response(answered.payload.data(), answered.payload.size(), response);
    return response;
}

}  // namespace

OBDUCK_TEST(a_factory_device_reports_identity_but_no_project_and_no_stable_id) {
    Rig rig;
    const DeviceState state = rig.load();
    OBDUCK_CHECK(!rig.loaded);
    OBDUCK_CHECK(state.device_id.empty());
    OBDUCK_CHECK(state.project_id.empty());
    OBDUCK_CHECK_EQ(state.project_revision, 0u);
    OBDUCK_CHECK(!state.configuration_fault);
    OBDUCK_CHECK(!state.storage_fault);

    const HelloResponse hello = hello_for(state);
    OBDUCK_CHECK_EQ(hello.provisioning_state, static_cast<uint32_t>(PROVISIONING_STATE_FACTORY));
    OBDUCK_CHECK_EQ(hello.factory_wifi_mac.length(), std::size_t{6});
    OBDUCK_CHECK(hello.device_id.empty());
    OBDUCK_CHECK(hello.project_id.empty());
}

OBDUCK_TEST(a_provisioned_device_reports_the_identity_of_its_active_configuration) {
    Rig rig;
    const std::vector<uint8_t> bundle = gauge_bundle(6, 4);
    OBDUCK_CHECK(rig.store.commit(bundle.data(), bundle.size(), 4) == StoreError::OK);

    const DeviceState state = rig.load();
    OBDUCK_CHECK(rig.loaded);
    OBDUCK_CHECK(!state.configuration_fault);
    OBDUCK_CHECK_EQ(state.project_revision, 4u);
    OBDUCK_CHECK_EQ(state.device_id.length(), std::size_t{16});
    OBDUCK_CHECK(std::memcmp(state.device_id.data(), test_ids().gauge, 16) == 0);
    OBDUCK_CHECK(std::memcmp(state.project_id.data(), test_ids().project, 16) == 0);

    // Its identity is the hash of the dictionary bytes it received, not a stored claim.
    const std::string text = committed_dictionary();
    obduck::crypto::Sha256Digest expected{};
    obduck::crypto::sha256(reinterpret_cast<const uint8_t*>(text.data()), text.size(), expected);
    OBDUCK_CHECK_EQ(state.dictionary_sha256.length(), std::size_t{32});
    OBDUCK_CHECK(std::memcmp(state.dictionary_sha256.data(), expected.data(), 32) == 0);

    const HelloResponse hello = hello_for(state);
    OBDUCK_CHECK_EQ(hello.provisioning_state, static_cast<uint32_t>(PROVISIONING_STATE_PROVISIONED));
    OBDUCK_CHECK_EQ(hello.project_revision, 4u);
    OBDUCK_CHECK(hello.device_id.equals(state.device_id));
    OBDUCK_CHECK(hello.project_id.equals(state.project_id));
}

OBDUCK_TEST(a_configuration_for_other_hardware_is_refused_and_reported_as_a_fault) {
    Rig rig;
    const std::vector<uint8_t> bundle = gauge_bundle(6, 3);
    OBDUCK_CHECK(rig.store.commit(bundle.data(), bundle.size(), 3) == StoreError::OK);

    DeviceState state;
    state.kind = DEVICE_ROLE_GAUGE;
    DeviceIdentity wrong = gauge_identity();
    wrong.hardware = "some-other-board";
    rig.loaded = load_active_configuration(rig.store, rig.dictionary, wrong, rig.buffer.data(),
                                           rig.buffer.size(), *rig.decoded, state);
    OBDUCK_CHECK(!rig.loaded);
    OBDUCK_CHECK(state.configuration_fault);
    // It does not run, and nothing a running configuration reports is claimed for it: no
    // dictionary, and no active bytes a repeat commit could be answered from.
    OBDUCK_CHECK(state.dictionary_sha256.empty());
    OBDUCK_CHECK(state.active_bundle_sha256.empty());
    OBDUCK_CHECK_EQ(state.active_bundle_bytes, uint64_t{0});
    // D-086: its stored IDs and revision stay, so it is still the project's device and is
    // reprovisioned only within that project.
    OBDUCK_CHECK(std::memcmp(state.device_id.data(), test_ids().gauge, 16) == 0);
    OBDUCK_CHECK(std::memcmp(state.project_id.data(), test_ids().project, 16) == 0);
    OBDUCK_CHECK_EQ(state.project_revision, 3u);
    // D-087: Hello says FAULTED, never PROVISIONED, and still names the kept project.
    const HelloResponse hello = hello_for(state);
    OBDUCK_CHECK_EQ(hello.provisioning_state, static_cast<uint32_t>(PROVISIONING_STATE_FAULTED));
    OBDUCK_CHECK(std::memcmp(hello.project_id.data(), test_ids().project, 16) == 0);
    OBDUCK_CHECK_EQ(hello.project_revision, 3u);
}

namespace {

// The rules a firmware update tightened: the stored dictionary no longer passes.
class RefusingDictionaryCheck : public DictionaryCheck {
public:
    bool is_canonical(const uint8_t*, std::size_t) const override {
        return false;
    }
};

Exchange begin_for(Dispatcher& dispatcher, const BundleManifest& manifest, uint8_t seed,
                   uint32_t request_id) {
    BeginProvisionRequest begin;
    begin.transaction_id = make_transaction_id(seed);
    begin.has_manifest = true;
    begin.manifest = manifest;
    begin.replace_pending = true;
    std::vector<uint8_t> payload(MAX_PROVISION_REQUEST_ENCODED, 0);
    std::size_t length = 0;
    encode_begin_provision_request(begin, payload.data(), payload.size(), length);
    payload.resize(length);
    return exchange_record(dispatcher, MessageType::BEGIN_PROVISION, request_id, payload);
}

}  // namespace

OBDUCK_TEST(a_faulted_device_still_refuses_another_projects_bundle) {
    // D-086: re-homing a device into another project takes the gesture, and a configuration
    // that no longer validates does not make the device anybody's.
    Rig rig;
    const std::vector<uint8_t> active = gauge_bundle(6, 3);
    OBDUCK_CHECK(rig.store.commit(active.data(), active.size(), 3) == StoreError::OK);
    DeviceState state;
    state.kind = DEVICE_ROLE_GAUGE;
    state.hardware_revision.assign(GAUGE_HARDWARE);
    const RefusingDictionaryCheck tightened;
    rig.loaded = load_active_configuration(rig.store, tightened, gauge_identity(), rig.buffer.data(),
                                           rig.buffer.size(), *rig.decoded, state);
    OBDUCK_CHECK(!rig.loaded);
    OBDUCK_CHECK(state.configuration_fault);

    MemoryStagingStore<16384> staging;
    Sha256Staged digest;
    UsbBundleActivator activator(rig.store, rig.dictionary, gauge_identity(), rig.buffer.data(),
                                 rig.buffer.size(), *rig.decoded);
    DispatcherConfig config;
    config.device = state;
    config.staging = &staging;
    config.digest = &digest;
    config.activator = &activator;
    Dispatcher dispatcher(config);
    OBDUCK_CHECK(ask_hello(dispatcher).ok());

    uint8_t other_project[16];
    fill_pattern(other_project, 16, 0x90);
    const std::vector<uint8_t> foreign = gauge_bundle(6, 4, other_project);
    const BundleManifest foreign_manifest = gauge_manifest(foreign, 4, other_project);

    // At BeginProvision, before a byte is staged.
    const Exchange began = begin_for(dispatcher, foreign_manifest, 0xc0, 10);
    OBDUCK_CHECK_EQ(began.status, static_cast<uint32_t>(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(began.detail, static_cast<uint32_t>(DetailCode::WRONG_TARGET));
    OBDUCK_CHECK(!dispatcher.staging_active());

    // And again at commit, from the project the store holds.
    const uint32_t sequence = rig.store.active_sequence();
    staging.clear();
    OBDUCK_CHECK(staging.write(0, foreign.data(), foreign.size()));
    const ActivationResult refused = activator.activate(staging, foreign.size(), foreign_manifest);
    OBDUCK_CHECK(!refused.activated);
    OBDUCK_CHECK(refused.status == StatusCode::INVALID_ARGUMENT);
    OBDUCK_CHECK_EQ(refused.detail_code, static_cast<uint32_t>(DetailCode::WRONG_TARGET));
    OBDUCK_CHECK_EQ(std::string(refused.reason), std::string("WRONG_PROJECT"));
    OBDUCK_CHECK_EQ(rig.store.active_sequence(), sequence);

    // Its own project, at its own revision, is how it recovers.
    const std::vector<uint8_t> own = gauge_bundle(9, 3);
    const BundleManifest own_manifest = gauge_manifest(own, 3);
    OBDUCK_CHECK(begin_for(dispatcher, own_manifest, 0xd0, 11).ok());
    staging.clear();
    OBDUCK_CHECK(staging.write(0, own.data(), own.size()));
    OBDUCK_CHECK(activator.activate(staging, own.size(), own_manifest).activated);
    OBDUCK_CHECK_EQ(rig.store.active_sequence(), sequence + 1);
}

OBDUCK_TEST(a_gauge_bundle_on_a_hub_is_a_configuration_fault) {
    Rig rig;
    const std::vector<uint8_t> bundle = gauge_bundle(6, 3);
    OBDUCK_CHECK(rig.store.commit(bundle.data(), bundle.size(), 3) == StoreError::OK);
    DeviceState state;
    DeviceIdentity hub;
    hub.role = obduck_ctl_DeviceRole_DEVICE_ROLE_HUB;
    hub.hardware = GAUGE_HARDWARE;
    OBDUCK_CHECK(!load_active_configuration(rig.store, rig.dictionary, hub, rig.buffer.data(),
                                            rig.buffer.size(), *rig.decoded, state));
    OBDUCK_CHECK(state.configuration_fault);
}

OBDUCK_TEST(an_oversize_active_configuration_for_the_buffer_is_a_storage_fault_not_a_crash) {
    Rig rig;
    const std::vector<uint8_t> bundle = gauge_bundle(6, 3);
    OBDUCK_CHECK(rig.store.commit(bundle.data(), bundle.size(), 3) == StoreError::OK);
    DeviceState state;
    std::vector<uint8_t> small(8, 0);
    OBDUCK_CHECK(!load_active_configuration(rig.store, rig.dictionary, gauge_identity(), small.data(),
                                            small.size(), *rig.decoded, state));
    OBDUCK_CHECK(state.storage_fault);
    OBDUCK_CHECK(state.project_id.empty());
}

OBDUCK_TEST(the_buffered_sha256_matches_the_real_digest_when_fed_in_blocks) {
    std::vector<uint8_t> scratch(1024, 0);
    BufferedSha256Digest digest(scratch.data(), scratch.size());
    digest.reset();
    const std::string text = "The quick brown fox jumps over the lazy dog";
    digest.update(reinterpret_cast<const uint8_t*>(text.data()), 10);
    digest.update(reinterpret_cast<const uint8_t*>(text.data()) + 10, text.size() - 10);
    uint8_t out[32];
    digest.finish(out);

    // The published SHA-256 of this sentence, so this is pinned to a standard, not to itself.
    const uint8_t expected[32] = {0xd7, 0xa8, 0xfb, 0xb3, 0x07, 0xd7, 0x80, 0x94, 0x69, 0xca, 0x9a,
                                  0xbc, 0xb0, 0x08, 0x2e, 0x4f, 0x8d, 0x56, 0x51, 0xe4, 0x6d, 0x3c,
                                  0xdb, 0x76, 0x2d, 0x02, 0xd0, 0xbf, 0x37, 0xc9, 0xe5, 0x92};
    OBDUCK_CHECK(std::memcmp(out, expected, 32) == 0);

    // Reset really resets.
    digest.reset();
    digest.update(reinterpret_cast<const uint8_t*>(text.data()), text.size());
    uint8_t again[32];
    digest.finish(again);
    OBDUCK_CHECK(std::memcmp(again, expected, 32) == 0);
}

OBDUCK_TEST(a_buffered_digest_overflow_fails_closed_rather_than_truncating) {
    std::vector<uint8_t> scratch(16, 0);
    BufferedSha256Digest digest(scratch.data(), scratch.size());
    digest.reset();
    const std::vector<uint8_t> big(64, 0x41);
    digest.update(big.data(), big.size());
    uint8_t truncated[32];
    digest.finish(truncated);

    uint8_t matching[32];
    obduck::crypto::Sha256Digest whole{};
    obduck::crypto::sha256(big.data(), 16, whole);
    std::memcpy(matching, whole.data(), 32);
    OBDUCK_CHECK(std::memcmp(truncated, matching, 32) != 0);
    obduck::crypto::sha256(big.data(), big.size(), whole);
    OBDUCK_CHECK(std::memcmp(truncated, whole.data(), 32) != 0);
}
