// The provisioning half of CommitProvision, alone and then stacked end to end.
//
// The end-to-end test is the one to read. It drives a real provisioning transaction as USB
// records - Hello, BeginProvision, every chunk, CommitProvision - through the real dispatcher,
// the real activator, the real validator with the Gauge's own dictionary parser, and the real
// configuration store. Then it reboots and reads the configuration back. No board is needed
// for any of it, which is the point: when the boards arrive, what is left to find out is the
// radio and the flash, not whether provisioning works.

#include "obduck/provisioning/usb_activator.hpp"

#include "obduck/crypto/crypto.hpp"
#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"
#include "pb_encode.h"

#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace obduck::provisioning;
using namespace obduck::usb_protocol;

namespace {

constexpr uint32_t ROLE_GAUGE_PB = obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE;
const char* const HARDWARE = "waveshare-amoled-143";
constexpr std::size_t STAGING_BYTES = 16384;
constexpr std::size_t SLOT_BYTES_E2E = 12288;

// --- storage ------------------------------------------------------------------------------

class RamSlots : public SlotStorage {
public:
    RamSlots() : bytes_(2 * SLOT_BYTES_E2E, 0xFF) {}
    std::size_t slot_bytes() const override {
        return SLOT_BYTES_E2E;
    }
    bool erase(uint8_t slot) override {
        if (fail_writes || slot >= 2) {
            return false;
        }
        std::memset(&bytes_[slot * SLOT_BYTES_E2E], 0xFF, SLOT_BYTES_E2E);
        return true;
    }
    bool write(uint8_t slot, std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (fail_writes || slot >= 2 || offset > SLOT_BYTES_E2E || length > SLOT_BYTES_E2E - offset) {
            return false;
        }
        std::memcpy(&bytes_[slot * SLOT_BYTES_E2E + offset], data, length);
        return true;
    }
    bool read(uint8_t slot, std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (slot >= 2 || offset > SLOT_BYTES_E2E || length > SLOT_BYTES_E2E - offset) {
            return false;
        }
        std::memcpy(out, &bytes_[slot * SLOT_BYTES_E2E + offset], length);
        return true;
    }
    bool fail_writes = false;

private:
    std::vector<uint8_t> bytes_;
};

// SHA-256 for the dispatcher's digest interface, by buffering: the bundle is a few KB.
class Sha256Digest : public Digest {
public:
    void reset() override {
        data_.clear();
    }
    void update(const uint8_t* data, std::size_t length) override {
        data_.insert(data_.end(), data, data + length);
    }
    void finish(uint8_t* out_32) override {
        obduck::crypto::Sha256Digest digest{};
        obduck::crypto::sha256(data_.data(), data_.size(), digest);
        std::memcpy(out_32, digest.data(), digest.size());
    }

private:
    std::vector<uint8_t> data_;
};

class GaugeDictionaryCheck : public DictionaryCheck {
public:
    bool is_canonical(const uint8_t* text, std::size_t length) const override {
        obduck::gauge_ui::SignalDictionary dictionary;
        return dictionary.parse(text, length) == obduck::gauge_ui::ParseStatus::OK;
    }
};

// --- a real Gauge bundle ------------------------------------------------------------------

std::string committed_dictionary() {
    const std::string path = std::string(obduck::vectors::testvectors_directory()) +
                             "/../generated/sigdict_canonical_v1.txt";
    std::ifstream file(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

void fill(uint8_t* out, std::size_t length, uint8_t seed) {
    for (std::size_t index = 0; index < length; index = index + 1) {
        out[index] = static_cast<uint8_t>(seed + index);
    }
}

struct Ids {
    uint8_t project[16];
    uint8_t gauge[16];
    uint8_t hub[16];
    Ids() {
        fill(project, 16, 0x10);
        fill(gauge, 16, 0x70);
        fill(hub, 16, 0x40);
    }
};
const Ids IDS;

std::vector<uint8_t> gauge_bundle(uint32_t channel = 6, uint32_t revision = 2,
                                  const uint8_t* project = IDS.project) {
    static Bundle bundle;
    bundle = obduck_provisioning_ProvisioningBundle_init_zero;
    bundle.format_version = 1;
    std::memcpy(bundle.project_id.bytes, project, 16);
    bundle.project_id.size = 16;
    bundle.project_revision = revision;
    std::memcpy(bundle.device_id.bytes, IDS.gauge, 16);
    bundle.device_id.size = 16;
    bundle.role = static_cast<obduck_ctl_DeviceRole>(ROLE_GAUGE_PB);
    std::strcpy(bundle.hardware, HARDWARE);
    bundle.espnow_channel = channel;
    fill(bundle.broadcast_key.bytes, 32, 0x01);
    bundle.broadcast_key.size = 32;
    const std::string text = committed_dictionary();
    std::memcpy(bundle.signal_dictionary.bytes, text.data(), text.size());
    bundle.signal_dictionary.size = static_cast<pb_size_t>(text.size());
    std::memcpy(bundle.hub_device_id.bytes, IDS.hub, 16);
    bundle.hub_device_id.size = 16;
    fill(bundle.hub_pair_root.bytes, 32, 0x21);
    bundle.hub_pair_root.size = 32;
    bundle.logical_address = 0x20;

    std::vector<uint8_t> out(STAGING_BYTES, 0);
    pb_ostream_t stream = pb_ostream_from_buffer(out.data(), out.size());
    pb_encode(&stream, obduck_provisioning_ProvisioningBundle_fields, &bundle);
    out.resize(stream.bytes_written);
    return out;
}

BundleManifest manifest_for(const std::vector<uint8_t>& bundle, uint32_t revision = 2,
                            const uint8_t* project = IDS.project) {
    BundleManifest manifest;
    manifest.bundle_format_version = SUPPORTED_BUNDLE_FORMAT_VERSION;
    manifest.target_device_id.assign(IDS.gauge, 16);
    manifest.target_hardware.assign(HARDWARE);
    manifest.project_id.assign(project, 16);
    manifest.project_revision = revision;
    manifest.encoded_size = bundle.size();
    manifest.decoded_size_limit = bundle.size();
    obduck::crypto::Sha256Digest digest{};
    obduck::crypto::sha256(bundle.data(), bundle.size(), digest);
    manifest.sha256.assign(digest.data(), digest.size());
    return manifest;
}

// A RAM staging slot whose long reads fail on demand. The dispatcher hashes the staged bytes in
// 64-byte blocks and the activator then reads them whole, so a limit above one block fails the
// activator's read alone: the read after the SHA-256 matched (docs/17 K12).
class FaultableStaging : public MemoryStagingStore<STAGING_BYTES> {
public:
    bool read(std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (fail_reads_longer_than != 0 && length > fail_reads_longer_than) {
            return false;
        }
        return MemoryStagingStore<STAGING_BYTES>::read(offset, out, length);
    }
    std::size_t fail_reads_longer_than = 0;
};

// --- one device: everything a Gauge wires together at boot ---------------------------------

struct Device {
    RamSlots slots;
    std::vector<uint8_t> store_work = std::vector<uint8_t>(SLOT_BYTES_E2E, 0);
    std::vector<uint8_t> bundle_buffer = std::vector<uint8_t>(STAGING_BYTES, 0);
    Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
    GaugeDictionaryCheck dictionary;
    ConfigStore store{slots, store_work.data(), store_work.size()};
    UsbBundleActivator activator{store, dictionary, identity(), bundle_buffer.data(),
                                 bundle_buffer.size(), decoded};
    FaultableStaging staging;
    Sha256Digest digest;
    Dispatcher* dispatcher = nullptr;

    static DeviceIdentity identity() {
        DeviceIdentity id;
        id.role = ROLE_GAUGE_PB;
        id.hardware = HARDWARE;
        return id;
    }

    Device() {
        store.recover();
        DispatcherConfig config;
        config.origin = TransportOrigin::LOCAL_USB;
        config.device.kind = DEVICE_ROLE_GAUGE;
        // Hello's hardware string is the one a bundle names (D-093).
        config.device.hardware_revision.assign(HARDWARE);
        const uint8_t mac[6] = {0x02, 0xdf, 0xa1, 0x01, 0x02, 0x03};
        config.device.factory_wifi_mac.assign(mac, sizeof(mac));
        // Factory fresh: no stable ID until the first commit assigns one.
        config.staging = &staging;
        config.digest = &digest;
        config.activator = &activator;
        dispatcher = new Dispatcher(config);
    }
    ~Device() {
        delete dispatcher;
    }
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
};

// --- USB records, the long way round -------------------------------------------------------

struct Answer {
    uint32_t status = 0xFFFFFFFFu;
    uint32_t detail = 0;
    std::string human_detail;
};

Answer exchange(Dispatcher& dispatcher, MessageType type, uint32_t request_id,
                const uint8_t* payload, std::size_t length) {
    UsbHeader header;
    header.major = PROTOCOL_MAJOR;
    header.minor = PROTOCOL_MINOR;
    header.message_type = static_cast<uint16_t>(type);
    header.flags = FLAG_REQUEST;
    header.request_id = request_id;
    header.payload_length = static_cast<uint32_t>(length);

    std::vector<uint8_t> wire(MAX_WIRE_RECORD_SIZE, 0);
    wire.resize(encode_record(header, length == 0 ? nullptr : payload, length, wire.data(), wire.size()));

    RecordReceiver receiver;
    ReceiveOutcome request;
    for (const uint8_t byte : wire) {
        const ReceiveOutcome outcome = receiver.push(byte);
        if (outcome.status != ReceiveStatus::NEED_MORE) {
            request = outcome;
        }
    }
    PeerContext console;
    console.role = PeerRole::CONSOLE;
    console.transport_authenticated = true;
    const Dispatcher::Reply reply = dispatcher.handle(request, console);

    Answer answer;
    RecordReceiver reply_receiver;
    for (std::size_t index = 0; index < reply.record_length; index = index + 1) {
        const ReceiveOutcome outcome = reply_receiver.push(reply.record[index]);
        if (outcome.status == ReceiveStatus::RECORD) {
            ResponseStatus preamble;
            if (decode_response_preamble(outcome.validation.payload,
                                         outcome.validation.payload_length, preamble)) {
                answer.status = preamble.status;
                answer.detail = preamble.detail_code;
                answer.human_detail.assign(preamble.human_detail.data(),
                                           preamble.human_detail.length());
            }
        }
    }
    return answer;
}

// Commits the transaction `provision` staged under `transaction_seed`, again if need be. A retry
// takes a new request ID: the same one is answered from the connection's cache (D-090).
Answer commit_staged(Device& device, const std::vector<uint8_t>& bundle, uint32_t revision,
                     uint8_t transaction_seed, uint32_t request_id,
                     const uint8_t* project = IDS.project) {
    const BundleManifest manifest = manifest_for(bundle, revision, project);
    uint8_t transaction[16];
    fill(transaction, 16, transaction_seed);
    CommitProvisionRequest commit;
    commit.transaction_id.assign(transaction, 16);
    commit.sha256 = manifest.sha256;
    commit.encoded_size = manifest.encoded_size;
    uint8_t buffer[MAX_PROVISION_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    encode_commit_provision_request(commit, buffer, sizeof(buffer), length);
    return exchange(*device.dispatcher, MessageType::COMMIT_PROVISION, request_id, buffer, length);
}

// Each call is its own transaction with its own request IDs. Reusing a transaction ID is
// answered from the dispatcher's "already active" path and never reaches the activator, which
// is how an earlier version of these tests passed without testing what their names said.
// Reusing request IDs with new payloads on one connection is REQUEST_ID_CONFLICT, correctly:
// a real Console draws them at random (D-064).
Answer provision(Device& device, const std::vector<uint8_t>& bundle, uint32_t revision = 2,
                 uint8_t transaction_seed = 0xc0, const uint8_t* project = IDS.project) {
    HelloRequest hello;
    hello.console_protocol_major = PROTOCOL_MAJOR;
    hello.console_version.assign("0.1.0");
    uint8_t buffer[MAX_PROVISION_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    encode_hello_request(hello, buffer, sizeof(buffer), length);
    const uint32_t base = static_cast<uint32_t>(transaction_seed) * 1000u;
    exchange(*device.dispatcher, MessageType::HELLO, base + 1, buffer, length);

    const BundleManifest manifest = manifest_for(bundle, revision, project);
    uint8_t transaction[16];
    fill(transaction, 16, transaction_seed);

    BeginProvisionRequest begin;
    begin.transaction_id.assign(transaction, 16);
    begin.has_manifest = true;
    begin.manifest = manifest;
    std::vector<uint8_t> begin_bytes(1024, 0);
    encode_begin_provision_request(begin, begin_bytes.data(), begin_bytes.size(), length);
    const Answer began = exchange(*device.dispatcher, MessageType::BEGIN_PROVISION, base + 2,
                                  begin_bytes.data(), length);
    if (began.status != 0) {
        return began;
    }

    uint32_t request_id = base + 3;
    for (std::size_t offset = 0; offset < bundle.size(); offset += MAX_PROVISION_CHUNK_BYTES) {
        const std::size_t block = bundle.size() - offset < MAX_PROVISION_CHUNK_BYTES
                                      ? bundle.size() - offset
                                      : MAX_PROVISION_CHUNK_BYTES;
        WriteProvisionChunkRequest chunk;
        chunk.transaction_id.assign(transaction, 16);
        chunk.offset = static_cast<uint32_t>(offset);
        chunk.data.assign(bundle.data() + offset, block);
        encode_write_provision_chunk_request(chunk, buffer, sizeof(buffer), length);
        exchange(*device.dispatcher, MessageType::WRITE_PROVISION_CHUNK, request_id, buffer, length);
        request_id = request_id + 1;
    }

    return commit_staged(device, bundle, revision, transaction_seed, request_id, project);
}

}  // namespace

OBDUCK_TEST(a_gauge_is_provisioned_over_usb_and_its_configuration_survives_a_reboot) {
    Device device;
    const std::vector<uint8_t> bundle = gauge_bundle();
    OBDUCK_CHECK(!device.store.has_active());

    const Answer committed = provision(device, bundle);
    OBDUCK_CHECK_EQ(committed.status, 0u);
    OBDUCK_CHECK_EQ(committed.human_detail, std::string(""));
    // The assigned stable ID is live now, not after the next boot.
    OBDUCK_CHECK(device.dispatcher->device().device_id.length() == 16 &&
                 std::memcmp(device.dispatcher->device().device_id.data(), IDS.gauge, 16) == 0);

    // Reboot: a fresh store over the same flash finds it, byte for byte.
    std::vector<uint8_t> work(SLOT_BYTES_E2E, 0);
    ConfigStore rebooted(device.slots, work.data(), work.size());
    rebooted.recover();
    OBDUCK_CHECK(rebooted.has_active());
    OBDUCK_CHECK_EQ(rebooted.active_revision(), 2u);
    std::vector<uint8_t> active(rebooted.active_length(), 0);
    OBDUCK_CHECK(rebooted.read_active(active.data(), active.size()));
    OBDUCK_CHECK(active == bundle);

    // And what it holds still validates, with the Gauge's own parser, and carries the keys.
    Bundle decoded = obduck_provisioning_ProvisioningBundle_init_zero;
    BundleExpectation expected;
    expected.device_id = IDS.gauge;
    expected.role = ROLE_GAUGE_PB;
    expected.hardware = HARDWARE;
    expected.project_id = IDS.project;
    expected.project_revision = 2;
    const GaugeDictionaryCheck parser;
    OBDUCK_CHECK(validate_bundle(active.data(), active.size(), expected, parser, decoded).ok());
    uint8_t root[32];
    fill(root, 32, 0x21);
    OBDUCK_CHECK(std::memcmp(decoded.hub_pair_root.bytes, root, 32) == 0);
}

OBDUCK_TEST(a_refused_bundle_is_reported_with_its_rule_and_nothing_is_stored) {
    Device device;
    const Answer committed = provision(device, gauge_bundle(0));
    OBDUCK_CHECK_EQ(committed.status, static_cast<uint32_t>(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(committed.detail, static_cast<uint32_t>(DetailCode::BUNDLE_CONTENT_INVALID));
    OBDUCK_CHECK_EQ(committed.human_detail, std::string("CHANNEL_INVALID"));
    OBDUCK_CHECK(!device.store.has_active());
    OBDUCK_CHECK(device.dispatcher->device().device_id.empty());
}

OBDUCK_TEST(a_newer_revision_replaces_the_active_one_through_the_store) {
    Device device;
    OBDUCK_CHECK_EQ(provision(device, gauge_bundle(6, 2), 2, 0xc0).status, 0u);
    const uint32_t first_sequence = device.store.active_sequence();

    OBDUCK_CHECK_EQ(provision(device, gauge_bundle(9, 3), 3, 0xd0).status, 0u);
    OBDUCK_CHECK_EQ(device.store.active_revision(), 3u);
    // A new slot was written: this went through the store, not an "already active" shortcut.
    OBDUCK_CHECK_EQ(device.store.active_sequence(), first_sequence + 1);
}

OBDUCK_TEST(the_same_revision_again_is_a_recommit_and_not_a_rollback) {
    Device device;
    OBDUCK_CHECK_EQ(provision(device, gauge_bundle(6, 2), 2, 0xc0).status, 0u);
    const uint32_t first_sequence = device.store.active_sequence();
    OBDUCK_CHECK_EQ(provision(device, gauge_bundle(6, 2), 2, 0xd0).status, 0u);
    OBDUCK_CHECK_EQ(device.store.active_revision(), 2u);
    OBDUCK_CHECK_EQ(device.store.active_sequence(), first_sequence + 1);
}

OBDUCK_TEST(an_older_revision_is_refused_and_the_active_one_stays) {
    Device device;
    OBDUCK_CHECK_EQ(provision(device, gauge_bundle(6, 3), 3, 0xc0).status, 0u);
    const uint32_t sequence = device.store.active_sequence();

    // BeginProvision already refuses a rollback before a byte is staged, so the activator
    // never sees it; the store's own rollback rule is the second line, tested in the
    // validator's suite.
    const Answer refused = provision(device, gauge_bundle(6, 2), 2, 0xd0);
    OBDUCK_CHECK_EQ(refused.status, static_cast<uint32_t>(StatusCode::WRONG_STATE));
    OBDUCK_CHECK_EQ(refused.detail, static_cast<uint32_t>(DetailCode::ROLLBACK_REVISION));
    OBDUCK_CHECK_EQ(device.store.active_revision(), 3u);
    OBDUCK_CHECK_EQ(device.store.active_sequence(), sequence);
}

OBDUCK_TEST(a_provisioned_device_refuses_another_projects_manifest_at_begin) {
    // D-086: moving a device to another project takes the gesture, never a USB transaction.
    Device device;
    OBDUCK_CHECK_EQ(provision(device, gauge_bundle(6, 2), 2, 0xc0).status, 0u);
    const uint32_t sequence = device.store.active_sequence();

    uint8_t other[16];
    fill(other, 16, 0x90);
    const Answer refused = provision(device, gauge_bundle(6, 3, other), 3, 0xd0, other);
    OBDUCK_CHECK_EQ(refused.status, static_cast<uint32_t>(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(refused.detail, static_cast<uint32_t>(DetailCode::WRONG_TARGET));
    OBDUCK_CHECK(!device.dispatcher->staging_active());
    OBDUCK_CHECK_EQ(device.store.active_sequence(), sequence);
    OBDUCK_CHECK(std::memcmp(device.dispatcher->device().project_id.data(), IDS.project, 16) == 0);

    // The same project at the next revision is what reprovisioning is.
    OBDUCK_CHECK_EQ(provision(device, gauge_bundle(6, 3), 3, 0xe0).status, 0u);
    OBDUCK_CHECK_EQ(device.store.active_sequence(), sequence + 1);
}

OBDUCK_TEST(a_commit_of_another_projects_bundle_is_refused_by_the_activator_too) {
    // The second line: whatever BeginProvision let through, the activator compares the bundle
    // with the project of the configuration the store holds.
    Device device;
    uint8_t other[16];
    fill(other, 16, 0x90);
    const std::vector<uint8_t> foreign = gauge_bundle(6, 3, other);
    const BundleManifest foreign_manifest = manifest_for(foreign, 3, other);
    auto run = [&](const std::vector<uint8_t>& bytes, const BundleManifest& manifest) {
        device.staging.clear();
        device.staging.write(0, bytes.data(), bytes.size());
        return device.activator.activate(device.staging, bytes.size(), manifest);
    };

    // A factory device has no project yet, so either one is its first.
    const std::vector<uint8_t> own = gauge_bundle(6, 2);
    OBDUCK_CHECK(run(own, manifest_for(own, 2)).activated);
    const uint32_t sequence = device.store.active_sequence();

    const ActivationResult refused = run(foreign, foreign_manifest);
    OBDUCK_CHECK(!refused.activated);
    OBDUCK_CHECK(refused.status == StatusCode::INVALID_ARGUMENT);
    OBDUCK_CHECK_EQ(refused.detail_code, static_cast<uint32_t>(DetailCode::WRONG_TARGET));
    OBDUCK_CHECK_EQ(std::string(refused.reason), std::string("WRONG_PROJECT"));
    OBDUCK_CHECK_EQ(device.store.active_sequence(), sequence);
    OBDUCK_CHECK_EQ(device.store.active_revision(), 2u);

    const std::vector<uint8_t> next = gauge_bundle(6, 3);
    OBDUCK_CHECK(run(next, manifest_for(next, 3)).activated);
    OBDUCK_CHECK_EQ(device.store.active_sequence(), sequence + 1);
}

OBDUCK_TEST(a_storage_failure_is_reported_as_one_and_the_previous_configuration_stays) {
    Device device;
    OBDUCK_CHECK_EQ(provision(device, gauge_bundle()).status, 0u);
    const uint32_t before = device.store.active_revision();

    device.slots.fail_writes = true;
    const Answer committed = provision(device, gauge_bundle(), 2, 0xd0);
    OBDUCK_CHECK_EQ(committed.status, static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
    OBDUCK_CHECK_EQ(committed.detail, static_cast<uint32_t>(DetailCode::CONFIGURATION_STORE_FAILED));
    OBDUCK_CHECK_EQ(committed.human_detail, std::string("STORAGE_FAILED"));
    OBDUCK_CHECK_EQ(device.store.active_revision(), before);
}

// D-099: a staging read that fails after the SHA-256 matched examined nothing, as one during the
// hash did not. The answer is a storage fault and the transaction stays staged, so the same
// commit activates once the read works.
OBDUCK_TEST(a_staging_read_fault_after_the_digest_matched_keeps_the_transaction_staged) {
    Device device;
    const std::vector<uint8_t> bundle = gauge_bundle();
    OBDUCK_CHECK(bundle.size() > 64);
    device.staging.fail_reads_longer_than = 64;

    const Answer faulted = provision(device, bundle, 2, 0xc0);
    OBDUCK_CHECK_EQ(faulted.status, static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
    OBDUCK_CHECK_EQ(faulted.detail, static_cast<uint32_t>(DetailCode::NONE));
    OBDUCK_CHECK_EQ(faulted.human_detail, std::string("STAGING_READ_FAILED"));
    OBDUCK_CHECK(device.dispatcher->staging_active());
    OBDUCK_CHECK_EQ(device.dispatcher->staged_next_offset(), static_cast<uint32_t>(bundle.size()));
    OBDUCK_CHECK(!device.store.has_active());

    device.staging.fail_reads_longer_than = 0;
    const Answer committed = commit_staged(device, bundle, 2, 0xc0, 0xc0u * 1000u + 900u);
    OBDUCK_CHECK_EQ(committed.status, 0u);
    OBDUCK_CHECK(!device.dispatcher->staging_active());
    OBDUCK_CHECK(device.store.has_active());
    OBDUCK_CHECK_EQ(device.store.active_revision(), 2u);
}

OBDUCK_TEST(a_staging_read_fault_in_the_activator_says_it_examined_nothing) {
    Device device;
    const std::vector<uint8_t> bundle = gauge_bundle();
    device.staging.write(0, bundle.data(), bundle.size());
    device.staging.fail_reads_longer_than = 64;
    const ActivationResult result =
        device.activator.activate(device.staging, bundle.size(), manifest_for(bundle));
    OBDUCK_CHECK(!result.activated);
    OBDUCK_CHECK(result.status == StatusCode::INTERNAL_ERROR);
    OBDUCK_CHECK_EQ(result.detail_code, static_cast<uint32_t>(DetailCode::NONE));
    OBDUCK_CHECK_EQ(std::string(result.reason), std::string("STAGING_READ_FAILED"));
    OBDUCK_CHECK(!result.bytes_examined);

    // Every refusal made after the read judged the bytes.
    device.staging.fail_reads_longer_than = 0;
    const std::vector<uint8_t> garbage(64, 0xff);
    device.staging.clear();
    device.staging.write(0, garbage.data(), garbage.size());
    const ActivationResult refused =
        device.activator.activate(device.staging, garbage.size(), manifest_for(bundle));
    OBDUCK_CHECK(!refused.activated);
    OBDUCK_CHECK(refused.bytes_examined);
}

OBDUCK_TEST(each_refusal_maps_onto_the_registry_code_that_already_says_it) {
    // Directly, without the transaction, so every mapping is visible in one place.
    Device device;
    std::vector<uint8_t> bundle = gauge_bundle();
    const BundleManifest good = manifest_for(bundle);

    auto run = [&](const std::vector<uint8_t>& bytes, const BundleManifest& manifest) {
        device.staging.clear();
        device.staging.write(0, bytes.data(), bytes.size());
        return device.activator.activate(device.staging, bytes.size(), manifest);
    };

    // A bundle addressed to another stable ID is WRONG_TARGET, as at BeginProvision.
    BundleManifest other_target = good;
    uint8_t other[16];
    fill(other, 16, 0xe0);
    other_target.target_device_id.assign(other, 16);
    ActivationResult result = run(bundle, other_target);
    OBDUCK_CHECK(!result.activated);
    OBDUCK_CHECK_EQ(result.detail_code, static_cast<uint32_t>(DetailCode::WRONG_TARGET));
    OBDUCK_CHECK_EQ(std::string(result.reason), std::string("WRONG_DEVICE"));

    // Bytes that are not a bundle at all are MALFORMED_PAYLOAD.
    const std::vector<uint8_t> garbage(64, 0xff);
    result = run(garbage, good);
    OBDUCK_CHECK_EQ(result.detail_code, static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));

    // A bundle larger than the decode buffer is refused before it is read.
    Device small_buffer_device;
    UsbBundleActivator tiny(small_buffer_device.store, small_buffer_device.dictionary,
                            Device::identity(), small_buffer_device.bundle_buffer.data(), 16,
                            small_buffer_device.decoded);
    small_buffer_device.staging.write(0, bundle.data(), bundle.size());
    result = tiny.activate(small_buffer_device.staging, bundle.size(), good);
    OBDUCK_CHECK_EQ(result.detail_code, static_cast<uint32_t>(DetailCode::BUNDLE_TOO_LARGE));
    OBDUCK_CHECK(result.status == StatusCode::OUT_OF_SPACE);
}
