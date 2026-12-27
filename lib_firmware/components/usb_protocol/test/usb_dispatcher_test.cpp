// Dispatcher authority and the provisioning transaction.
//
// The authority half is the reason gate G2 exists as a gate rather than a task: D-048 says a
// Gauge cannot mutate Hub state and docs/17-mvp-usb-protocol.md says the CAN-mode and poller
// surfaces are reachable only over a directly attached USB interface. Those are safety
// boundaries on a device wired to a moving car, so they are driven from the shared vector
// file that the Console runs too, not from assertions written twice.

#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"

#include "usb_test_support.hpp"

#include "obduck_test.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

using namespace obduck::usb_protocol;  // NOLINT: a test of one component's whole surface

using obduck::usb_protocol::test_support::feed_stream;
using obduck::usb_protocol::test_support::hex_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

namespace {

constexpr std::size_t STAGING_CAPACITY = 4096;

// A deterministic stand-in for SHA-256. What is under test is that the dispatcher refuses a
// commit whose whole-object digest does not match the manifest, not the strength of the
// hash; production injects the real one through the same interface.
class TestDigest : public Digest {
public:
    void reset() override {
        for (std::size_t index = 0; index < 4; ++index) {
            lanes_[index] = 0x243f6a8885a308d3ull ^ (index * 0x9e3779b97f4a7c15ull);
        }
        position_ = 0;
    }

    void update(const uint8_t* data, std::size_t length) override {
        for (std::size_t index = 0; index < length; ++index) {
            uint64_t& lane = lanes_[position_ % 4];
            lane ^= static_cast<uint64_t>(data[index]) + (position_ * 31u);
            lane *= 1099511628211ull;
            lane ^= lane >> 29;
            ++position_;
        }
    }

    void finish(uint8_t* out_32) override {
        for (std::size_t lane_index = 0; lane_index < 4; ++lane_index) {
            for (std::size_t byte_index = 0; byte_index < 8; ++byte_index) {
                out_32[lane_index * 8 + byte_index] =
                    static_cast<uint8_t>((lanes_[lane_index] >> (byte_index * 8)) & 0xff);
            }
        }
    }

private:
    uint64_t lanes_[4] = {};
    std::size_t position_ = 0;
};

struct Answer {
    bool has_record = false;
    uint16_t message_type = 0;
    uint32_t request_id = 0;
    uint16_t flags = 0;
    uint8_t major = 0;
    uint32_t status = 0;
    uint32_t detail = 0;
    std::vector<uint8_t> payload;
};

// One complete exchange: encode a request, push it through a real receiver byte by byte,
// dispatch it, then decode the reply the same way. Nothing here shortcuts the framing,
// because an authority rule that only holds when the caller is polite is not a rule.
Answer exchange(Dispatcher& dispatcher, uint16_t message_type, uint32_t request_id,
                const std::vector<uint8_t>& payload, const PeerContext& peer,
                uint8_t major = PROTOCOL_MAJOR, uint16_t flags = FLAG_REQUEST,
                uint8_t minor = PROTOCOL_MINOR) {
    UsbHeader header;
    header.major = major;
    header.minor = minor;
    header.message_type = message_type;
    header.flags = flags;
    header.request_id = request_id;
    header.payload_length = static_cast<uint32_t>(payload.size());

    std::vector<uint8_t> wire(MAX_WIRE_RECORD_SIZE, 0);
    const std::size_t written =
        encode_record(header, payload.empty() ? nullptr : payload.data(), payload.size(),
                      wire.data(), wire.size());
    wire.resize(written);

    RecordReceiver receiver;
    ReceiveOutcome final_outcome;
    for (const uint8_t byte : wire) {
        const ReceiveOutcome outcome = receiver.push(byte);
        if (outcome.status != ReceiveStatus::NEED_MORE) {
            final_outcome = outcome;
        }
    }

    const Dispatcher::Reply reply = dispatcher.handle(final_outcome, peer);
    Answer answer;
    if (!reply.has_record) {
        return answer;
    }

    RecordReceiver reply_receiver;
    const std::vector<uint8_t> reply_wire(reply.record, reply.record + reply.record_length);
    const auto fed = feed_stream(reply_receiver, reply_wire);
    if (fed.records.size() != 1) {
        return answer;
    }
    const ValidationResult& validation = fed.outcomes.at(0).validation;

    answer.has_record = true;
    answer.message_type = validation.header.message_type;
    answer.request_id = validation.header.request_id;
    answer.flags = validation.header.flags;
    answer.major = validation.header.major;
    answer.payload.assign(validation.payload, validation.payload + validation.payload_length);

    ResponseStatus preamble;
    if (decode_response_preamble(answer.payload.data(), answer.payload.size(), preamble)) {
        answer.status = preamble.status;
        answer.detail = preamble.detail_code;
    }
    return answer;
}

DeviceState make_hub_state() {
    DeviceState state;
    state.kind = DEVICE_ROLE_HUB;
    // The hardware string a bundle for this device names (D-093), and the project
    // make_manifest() names: a provisioned Hub, which is what serves a subscription (D-090).
    state.hardware_revision.assign("esp32s3-hub-rev-b");
    state.firmware_version.assign("0.1.0+test");
    const uint8_t mac[6] = {0x7c, 0xdf, 0xa1, 0x01, 0x02, 0x03};
    state.factory_wifi_mac.assign(mac, sizeof(mac));
    uint8_t device_id[16];
    for (std::size_t index = 0; index < 16; ++index) {
        device_id[index] = static_cast<uint8_t>(0x10 + index);
    }
    state.device_id.assign(device_id, sizeof(device_id));
    uint8_t project[16];
    for (std::size_t index = 0; index < 16; ++index) {
        project[index] = static_cast<uint8_t>(0xa0 + index);
    }
    state.project_id.assign(project, sizeof(project));
    uint8_t dictionary[32];
    for (std::size_t index = 0; index < 32; ++index) {
        dictionary[index] = static_cast<uint8_t>((index * 7 + 3) & 0xff);
    }
    state.dictionary_sha256.assign(dictionary, sizeof(dictionary));
    state.project_revision = 0;
    state.max_telemetry_hz = 50;
    return state;
}

PeerContext console_peer() {
    PeerContext peer;
    peer.role = PeerRole::CONSOLE;
    peer.transport_authenticated = true;
    return peer;
}

std::vector<uint8_t> encode_payload_hello() {
    HelloRequest request;
    request.console_protocol_major = PROTOCOL_MAJOR;
    request.console_version.assign("0.1.0");
    uint8_t buffer[MAX_HELLO_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    encode_hello_request(request, buffer, sizeof(buffer), length);
    return std::vector<uint8_t>(buffer, buffer + length);
}

std::vector<uint8_t> bundle_bytes(std::size_t length) {
    std::vector<uint8_t> bundle(length, 0);
    for (std::size_t index = 0; index < length; ++index) {
        bundle[index] = static_cast<uint8_t>((index * 13 + 7) & 0xff);
    }
    return bundle;
}

void digest_of(const std::vector<uint8_t>& data, uint8_t* out_32) {
    TestDigest digest;
    digest.reset();
    digest.update(data.empty() ? nullptr : data.data(), data.size());
    digest.finish(out_32);
}

TransactionId make_transaction_id(uint8_t seed) {
    uint8_t bytes[16];
    for (std::size_t index = 0; index < 16; ++index) {
        bytes[index] = static_cast<uint8_t>(seed + index);
    }
    TransactionId id;
    id.assign(bytes, sizeof(bytes));
    return id;
}

BundleManifest make_manifest(const DeviceState& device, const std::vector<uint8_t>& bundle,
                             uint32_t revision) {
    BundleManifest manifest;
    manifest.bundle_format_version = SUPPORTED_BUNDLE_FORMAT_VERSION;
    manifest.target_device_id = device.device_id;
    manifest.target_hardware.assign("esp32s3-hub-rev-b");
    uint8_t project[16];
    for (std::size_t index = 0; index < 16; ++index) {
        project[index] = static_cast<uint8_t>(0xa0 + index);
    }
    manifest.project_id.assign(project, sizeof(project));
    manifest.project_revision = revision;
    manifest.encoded_size = bundle.size();
    manifest.decoded_size_limit = bundle.size();
    uint8_t sha[32];
    digest_of(bundle, sha);
    manifest.sha256.assign(sha, sizeof(sha));
    return manifest;
}

std::vector<uint8_t> encode_begin(const TransactionId& transaction,
                                  const BundleManifest& manifest, bool replace_pending) {
    BeginProvisionRequest request;
    request.transaction_id = transaction;
    request.has_manifest = true;
    request.manifest = manifest;
    request.replace_pending = replace_pending;
    uint8_t buffer[MAX_PROVISION_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    encode_begin_provision_request(request, buffer, sizeof(buffer), length);
    return std::vector<uint8_t>(buffer, buffer + length);
}

std::vector<uint8_t> encode_chunk(const TransactionId& transaction, uint32_t offset,
                                  const uint8_t* data, std::size_t data_length) {
    WriteProvisionChunkRequest request;
    request.transaction_id = transaction;
    request.offset = offset;
    request.data.assign(data, data_length);
    uint8_t buffer[MAX_PROVISION_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    encode_write_provision_chunk_request(request, buffer, sizeof(buffer), length);
    return std::vector<uint8_t>(buffer, buffer + length);
}

std::vector<uint8_t> encode_commit(const TransactionId& transaction,
                                   const BundleManifest& manifest, bool corrupt_hash) {
    CommitProvisionRequest request;
    request.transaction_id = transaction;
    request.sha256 = manifest.sha256;
    if (corrupt_hash) {
        uint8_t bytes[32];
        for (std::size_t index = 0; index < 32; ++index) {
            bytes[index] = manifest.sha256.data()[index];
        }
        bytes[0] = static_cast<uint8_t>(bytes[0] ^ 0x01);
        request.sha256.assign(bytes, sizeof(bytes));
    }
    request.encoded_size = manifest.encoded_size;
    uint8_t buffer[MAX_PROVISION_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    encode_commit_provision_request(request, buffer, sizeof(buffer), length);
    return std::vector<uint8_t>(buffer, buffer + length);
}

PeerRole role_from_name(const std::string& name) {
    if (name == "console") {
        return PeerRole::CONSOLE;
    }
    if (name == "gauge") {
        return PeerRole::GAUGE;
    }
    if (name == "bridge") {
        return PeerRole::BRIDGE;
    }
    return PeerRole::UNKNOWN;
}

// Stands in for the provisioning component. Records exactly what the commit path handed it
// and answers with whatever the test set, accepting by default.
class TestActivator : public ConfigurationActivator {
public:
    ActivationResult activate(const StagingStore& staging, std::size_t length,
                              const BundleManifest& manifest) override {
        calls = calls + 1;
        staged.assign(length, 0);
        staged_read_ok = length == 0 || staging.read(0, staged.data(), length);
        revision = manifest.project_revision;
        return result;
    }

    static ActivationResult accepted() {
        ActivationResult result;
        result.activated = true;
        return result;
    }

    ActivationResult result = accepted();
    int calls = 0;
    std::vector<uint8_t> staged;
    bool staged_read_ok = false;
    uint32_t revision = 0;
};

// One dispatcher plus the objects it borrows, so a test does not have to keep four
// locals alive in the right order.
class Fixture {
public:
    explicit Fixture(TransportOrigin origin = TransportOrigin::LOCAL_USB,
                     uint32_t kind = DEVICE_ROLE_HUB, bool with_activator = true,
                     bool assigned_identity = true, const StatusSource* status_source = nullptr) {
        DispatcherConfig config;
        config.origin = origin;
        config.device = make_hub_state();
        config.device.kind = kind;
        if (!assigned_identity) {
            config.device.device_id.clear();
        }
        config.staging = &staging_;
        config.digest = &digest_;
        config.activator = with_activator ? &activator_ : nullptr;
        config.status_source = status_source;
        dispatcher_ = new Dispatcher(config);
    }

    ~Fixture() {
        delete dispatcher_;
    }

    Fixture(const Fixture&) = delete;
    Fixture& operator=(const Fixture&) = delete;

    Dispatcher& dispatcher() {
        return *dispatcher_;
    }

    MemoryStagingStore<STAGING_CAPACITY>& staging() {
        return staging_;
    }

    TestActivator& activator() {
        return activator_;
    }

    void complete_hello() {
        exchange(*dispatcher_, static_cast<uint16_t>(MessageType::HELLO), 1,
                 encode_payload_hello(), console_peer());
    }

private:
    MemoryStagingStore<STAGING_CAPACITY> staging_;
    TestDigest digest_;
    TestActivator activator_;
    Dispatcher* dispatcher_ = nullptr;
};

// Begins a transaction for `bundle` and writes every chunk, stopping short of commit.
void stage_bundle(Fixture& fixture, const TransactionId& transaction,
                  const BundleManifest& manifest, const std::vector<uint8_t>& bundle) {
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 200,
             encode_begin(transaction, manifest, false), console_peer());
    uint32_t request_id = 201;
    std::size_t offset = 0;
    while (offset < bundle.size()) {
        const std::size_t block = bundle.size() - offset < MAX_PROVISION_CHUNK_BYTES
                                      ? bundle.size() - offset
                                      : MAX_PROVISION_CHUNK_BYTES;
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
                 request_id,
                 encode_chunk(transaction, static_cast<uint32_t>(offset), bundle.data() + offset,
                              block),
                 console_peer());
        offset += block;
        request_id = request_id + 1;
    }
}

Answer commit_bundle(Fixture& fixture, const TransactionId& transaction,
                     const BundleManifest& manifest) {
    return exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::COMMIT_PROVISION),
                    300, encode_commit(transaction, manifest, false), console_peer());
}

}  // namespace

// --- the shared authority corpus --------------------------------------------

// --- staging persistence and the commit-reboot handshake -------------------------------------

namespace {

// A staging slot that can fail on demand and remembers a transaction across a "reboot",
// which is the shape a flash-backed one has. The real flash store has its own suite in
// lib_firmware/components/provisioning; this pins what the dispatcher does with the seam.
class ScriptedStaging : public StagingStore {
public:
    std::size_t capacity() const override {
        return bytes.size();
    }

    bool clear() override {
        if (fail_clear) {
            return false;
        }
        for (uint8_t& byte : bytes) {
            byte = 0;
        }
        has_record = false;
        return true;
    }

    bool write(std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (fail_write || offset + length > bytes.size()) {
            return false;
        }
        std::copy(data, data + length, bytes.begin() + static_cast<std::ptrdiff_t>(offset));
        return true;
    }

    bool read(std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (fail_read || offset + length > bytes.size()) {
            return false;
        }
        std::copy(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                  bytes.begin() + static_cast<std::ptrdiff_t>(offset + length), out);
        return true;
    }

    bool open_transaction(const TransactionId& transaction_id,
                          const BundleManifest& manifest) override {
        if (fail_open || !clear()) {
            return false;
        }
        record.transaction_id = transaction_id;
        record.manifest = manifest;
        record.next_offset = 0;
        has_record = true;
        return true;
    }

    bool record_progress(uint32_t next_offset) override {
        if (fail_progress) {
            return false;
        }
        record.next_offset = next_offset;
        return true;
    }

    bool recover_transaction(StagedTransaction& out) const override {
        if (!has_record) {
            return false;
        }
        out = record;
        return true;
    }

    std::vector<uint8_t> bytes = std::vector<uint8_t>(STAGING_CAPACITY, 0);
    StagedTransaction record;
    bool has_record = false;
    bool fail_open = false;
    bool fail_write = false;
    bool fail_progress = false;
    bool fail_clear = false;
    bool fail_read = false;
};

struct StagingDevice {
    ScriptedStaging staging;
    TestDigest digest;
    TestActivator activator;
    std::unique_ptr<Dispatcher> dispatcher;

    explicit StagingDevice(const DeviceState& state) {
        reboot(state);
    }

    void reboot(const DeviceState& state) {
        DispatcherConfig config;
        config.origin = TransportOrigin::LOCAL_USB;
        config.device = state;
        config.staging = &staging;
        config.digest = &digest;
        config.activator = &activator;
        dispatcher.reset(new Dispatcher(config));
    }
};

std::string human_detail_of(const Answer& answer) {
    ResponseStatus preamble;
    if (!decode_response_preamble(answer.payload.data(), answer.payload.size(), preamble)) {
        return "<undecodable>";
    }
    return std::string(preamble.human_detail.data(), preamble.human_detail.length());
}

}  // namespace

OBDUCK_TEST(a_pending_transaction_recovered_at_boot_is_reported_and_resumes) {
    const std::vector<uint8_t> bundle(1500, 0x5a);
    const DeviceState state = make_hub_state();
    const TransactionId transaction = make_transaction_id(0x70);
    const BundleManifest manifest = make_manifest(state, bundle, 2);

    StagingDevice device(state);
    Answer hello = exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1,
                            encode_payload_hello(), console_peer());
    OBDUCK_CHECK_EQ(hello.status, static_cast<uint32_t>(StatusCode::OK));
    exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 2,
             encode_begin(transaction, manifest, false), console_peer());
    exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 3,
             encode_chunk(transaction, 0, bundle.data(), 1024), console_peer());
    OBDUCK_CHECK_EQ(device.staging.record.next_offset, 1024u);

    // The next boot builds a new dispatcher over the same store and finds the transaction.
    device.reboot(state);
    OBDUCK_CHECK(device.dispatcher->staging_active());
    OBDUCK_CHECK_EQ(device.dispatcher->staged_next_offset(), 1024u);

    hello = exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::HELLO), 10,
                     encode_payload_hello(), console_peer());
    HelloResponse response;
    OBDUCK_CHECK(decode_hello_response(hello.payload.data(), hello.payload.size(), response));
    OBDUCK_CHECK_EQ(response.provisioning_state,
                    static_cast<uint32_t>(PROVISIONING_STATE_PENDING_TRANSACTION));
    OBDUCK_CHECK(response.pending_transaction_id.equals(transaction));

    // The duplicate-chunk retry window does not survive a reboot: the Console asks where to
    // continue instead of re-sending the last chunk blind, which is transaction step 4.
    const Answer blind_retry =
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 11,
                 encode_chunk(transaction, 0, bundle.data(), 1024), console_peer());
    OBDUCK_CHECK_EQ(blind_retry.detail, static_cast<uint32_t>(DetailCode::NON_CONTIGUOUS_CHUNK));

    const Answer rest =
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 12,
                 encode_chunk(transaction, 1024, bundle.data() + 1024, bundle.size() - 1024),
                 console_peer());
    OBDUCK_CHECK_EQ(rest.status, static_cast<uint32_t>(StatusCode::OK));
    const Answer commit =
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 13,
                 encode_commit(transaction, manifest, false), console_peer());
    OBDUCK_CHECK_EQ(commit.status, static_cast<uint32_t>(StatusCode::OK));
    OBDUCK_CHECK(!device.staging.has_record);
}

OBDUCK_TEST(a_staging_failure_at_each_step_is_named_in_human_detail_and_nothing_is_reported_open) {
    const std::vector<uint8_t> bundle(600, 0x6b);
    const DeviceState state = make_hub_state();
    const TransactionId transaction = make_transaction_id(0x71);
    const BundleManifest manifest = make_manifest(state, bundle, 2);

    {
        StagingDevice device(state);
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1,
                 encode_payload_hello(), console_peer());
        device.staging.fail_open = true;
        const Answer begin = exchange(*device.dispatcher,
                                      static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 2,
                                      encode_begin(transaction, manifest, false), console_peer());
        OBDUCK_CHECK_EQ(begin.status, static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
        OBDUCK_CHECK_EQ(human_detail_of(begin), std::string("STAGING_OPEN_FAILED"));
        OBDUCK_CHECK(!device.dispatcher->staging_active());
    }
    {
        StagingDevice device(state);
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1,
                 encode_payload_hello(), console_peer());
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 2,
                 encode_begin(transaction, manifest, false), console_peer());
        device.staging.fail_write = true;
        const Answer chunk = exchange(*device.dispatcher,
                                      static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 3,
                                      encode_chunk(transaction, 0, bundle.data(), 100), console_peer());
        OBDUCK_CHECK_EQ(chunk.status, static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
        OBDUCK_CHECK_EQ(human_detail_of(chunk), std::string("STAGING_WRITE_FAILED"));
        OBDUCK_CHECK_EQ(device.dispatcher->staged_next_offset(), 0u);
    }
    {
        StagingDevice device(state);
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1,
                 encode_payload_hello(), console_peer());
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 2,
                 encode_begin(transaction, manifest, false), console_peer());
        device.staging.fail_progress = true;
        const Answer chunk = exchange(*device.dispatcher,
                                      static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 3,
                                      encode_chunk(transaction, 0, bundle.data(), 100), console_peer());
        OBDUCK_CHECK_EQ(chunk.status, static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
        OBDUCK_CHECK_EQ(human_detail_of(chunk), std::string("STAGING_PROGRESS_FAILED"));
        // The progress the device claims is what it knows durably, nothing more.
        OBDUCK_CHECK_EQ(device.dispatcher->staged_next_offset(), 0u);
    }
    {
        StagingDevice device(state);
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1,
                 encode_payload_hello(), console_peer());
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 2,
                 encode_begin(transaction, manifest, false), console_peer());
        device.staging.fail_clear = true;
        AbortProvisionRequest abort_request;
        abort_request.transaction_id = transaction;
        uint8_t buffer[MAX_PROVISION_REQUEST_ENCODED] = {};
        std::size_t length = 0;
        OBDUCK_CHECK(encode_abort_provision_request(abort_request, buffer, sizeof(buffer), length));
        const Answer aborted = exchange(*device.dispatcher,
                                        static_cast<uint16_t>(MessageType::ABORT_PROVISION), 3,
                                        std::vector<uint8_t>(buffer, buffer + length), console_peer());
        OBDUCK_CHECK_EQ(aborted.status, static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
        OBDUCK_CHECK_EQ(human_detail_of(aborted), std::string("STAGING_CLEAR_FAILED"));
        OBDUCK_CHECK(device.dispatcher->device().storage_fault);
    }
    {
        // No staging slot at all: every board this runs on has the partitions, so this is
        // the case of a build whose partition table was flashed wrong, and it says so.
        DeviceState no_staging_state = make_hub_state();
        DispatcherConfig config;
        config.device = no_staging_state;
        Dispatcher dispatcher(config);
        exchange(dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1, encode_payload_hello(),
                 console_peer());
        const Answer begin = exchange(dispatcher, static_cast<uint16_t>(MessageType::BEGIN_PROVISION),
                                      2, encode_begin(transaction, manifest, false), console_peer());
        OBDUCK_CHECK_EQ(begin.status, static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
        OBDUCK_CHECK_EQ(human_detail_of(begin), std::string("STAGING_UNAVAILABLE"));
    }
}

// D-085: staged bytes that fail verification are worth nothing, so a refused commit drops them.
OBDUCK_TEST(a_digest_mismatch_at_commit_names_the_failure_and_drops_the_staged_bytes) {
    const std::vector<uint8_t> bundle(600, 0x6b);
    const DeviceState state = make_hub_state();
    const TransactionId transaction = make_transaction_id(0x72);
    const BundleManifest manifest = make_manifest(state, bundle, 2);
    Fixture fixture;
    fixture.complete_hello();
    stage_bundle(fixture, transaction, manifest, bundle);
    // Corrupt the staged bytes, as a flipped flash cell would.
    uint8_t flipped = 0;
    OBDUCK_CHECK(fixture.staging().read(100, &flipped, 1));
    flipped = static_cast<uint8_t>(flipped ^ 0x40u);
    OBDUCK_CHECK(fixture.staging().write(100, &flipped, 1));

    const Answer commit = commit_bundle(fixture, transaction, manifest);
    OBDUCK_CHECK_EQ(commit.status, static_cast<uint32_t>(StatusCode::INTEGRITY_FAILED));
    OBDUCK_CHECK_EQ(commit.detail, static_cast<uint32_t>(DetailCode::DIGEST_MISMATCH));
    OBDUCK_CHECK_EQ(human_detail_of(commit), std::string("STAGED_BYTES_MISMATCH"));
    OBDUCK_CHECK(!fixture.dispatcher().staging_active());
    OBDUCK_CHECK(fixture.activator().staged.empty());
}

// D-085 and D-090: a staging read that fails while the commit hashes the staged bytes examined
// nothing. It is a storage fault, INTERNAL_ERROR / NONE, and the transaction stays staged, so
// the same commit succeeds once the read does.
OBDUCK_TEST(a_staging_read_fault_while_the_commit_hashes_is_an_internal_error_and_keeps_staging) {
    const std::vector<uint8_t> bundle(1500, 0x6c);
    const DeviceState state = make_hub_state();
    const TransactionId transaction = make_transaction_id(0x74);
    const BundleManifest manifest = make_manifest(state, bundle, 2);
    StagingDevice device(state);
    exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1,
             encode_payload_hello(), console_peer());
    exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 2,
             encode_begin(transaction, manifest, false), console_peer());
    exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 3,
             encode_chunk(transaction, 0, bundle.data(), 1024), console_peer());
    exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 4,
             encode_chunk(transaction, 1024, bundle.data() + 1024, 476), console_peer());
    OBDUCK_CHECK_EQ(device.dispatcher->staged_next_offset(), 1500u);

    device.staging.fail_read = true;
    const Answer faulted =
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 5,
                 encode_commit(transaction, manifest, false), console_peer());
    OBDUCK_CHECK_EQ(faulted.status, static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
    OBDUCK_CHECK_EQ(faulted.detail, static_cast<uint32_t>(DetailCode::NONE));
    OBDUCK_CHECK_EQ(human_detail_of(faulted), std::string("STAGING_READ_FAILED"));
    OBDUCK_CHECK(device.dispatcher->staging_active());
    OBDUCK_CHECK_EQ(device.dispatcher->staged_next_offset(), 1500u);
    OBDUCK_CHECK(device.staging.has_record);
    OBDUCK_CHECK_EQ(device.activator.calls, 0);
    OBDUCK_CHECK_EQ(device.dispatcher->device().project_revision, state.project_revision);

    // GetProvisionStatus, which the Console reads after a refused commit (D-090), still
    // reports the transaction complete.
    const Answer status =
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::GET_PROVISION_STATUS), 6,
                 {}, console_peer());
    GetProvisionStatusResponse reported;
    OBDUCK_CHECK(decode_get_provision_status_response(status.payload.data(),
                                                      status.payload.size(), reported));
    OBDUCK_CHECK(reported.transaction_active);
    OBDUCK_CHECK_EQ(reported.next_offset, 1500u);

    device.staging.fail_read = false;
    const Answer committed =
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 7,
                 encode_commit(transaction, manifest, false), console_peer());
    OBDUCK_CHECK_EQ(committed.status, static_cast<uint32_t>(StatusCode::OK));
    OBDUCK_CHECK_EQ(device.activator.calls, 1);
    OBDUCK_CHECK(device.activator.staged == bundle);
    OBDUCK_CHECK(!device.dispatcher->staging_active());
}

// D-099: a build with nothing to hash the staged bytes examined none of them. It refuses as the
// object commit does, INTERNAL_ERROR / NONE with DIGEST_UNAVAILABLE, and keeps the transaction
// staged instead of treating it as bytes that failed their SHA-256.
OBDUCK_TEST(a_commit_with_no_digest_refuses_digest_unavailable_and_keeps_staging) {
    const std::vector<uint8_t> bundle(600, 0x6d);
    const DeviceState state = make_hub_state();
    const TransactionId transaction = make_transaction_id(0x75);
    const BundleManifest manifest = make_manifest(state, bundle, 2);
    ScriptedStaging staging;
    TestActivator activator;
    DispatcherConfig config;
    config.origin = TransportOrigin::LOCAL_USB;
    config.device = state;
    config.staging = &staging;
    config.activator = &activator;
    Dispatcher dispatcher(config);
    exchange(dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1, encode_payload_hello(),
             console_peer());
    exchange(dispatcher, static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 2,
             encode_begin(transaction, manifest, false), console_peer());
    exchange(dispatcher, static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 3,
             encode_chunk(transaction, 0, bundle.data(), bundle.size()), console_peer());
    OBDUCK_CHECK_EQ(dispatcher.staged_next_offset(), 600u);

    const Answer commit =
        exchange(dispatcher, static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 4,
                 encode_commit(transaction, manifest, false), console_peer());
    OBDUCK_CHECK_EQ(commit.status, static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
    OBDUCK_CHECK_EQ(commit.detail, static_cast<uint32_t>(DetailCode::NONE));
    OBDUCK_CHECK_EQ(human_detail_of(commit), std::string("DIGEST_UNAVAILABLE"));
    OBDUCK_CHECK(dispatcher.staging_active());
    OBDUCK_CHECK_EQ(dispatcher.staged_next_offset(), 600u);
    OBDUCK_CHECK(staging.has_record);
    OBDUCK_CHECK_EQ(activator.calls, 0);
}

// D-099: the activator, not the detail code, says whether it judged the bytes. A refusal made
// before it examined them keeps staging; every other refusal drops it (D-085).
OBDUCK_TEST(staging_after_an_activator_refusal_follows_its_bytes_examined_flag) {
    const std::vector<uint8_t> bundle(600, 0x6e);
    const DeviceState state = make_hub_state();
    const BundleManifest manifest = make_manifest(state, bundle, 2);
    for (const bool examined : {false, true}) {
        const TransactionId transaction = make_transaction_id(examined ? 0x77 : 0x76);
        StagingDevice device(state);
        ActivationResult refusal;
        refusal.activated = false;
        refusal.bytes_examined = examined;
        refusal.status = StatusCode::INTERNAL_ERROR;
        refusal.detail_code = static_cast<uint32_t>(DetailCode::NONE);
        refusal.reason = "STAGING_READ_FAILED";
        device.activator.result = refusal;
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1,
                 encode_payload_hello(), console_peer());
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 2,
                 encode_begin(transaction, manifest, false), console_peer());
        exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 3,
                 encode_chunk(transaction, 0, bundle.data(), bundle.size()), console_peer());
        const Answer commit =
            exchange(*device.dispatcher, static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 4,
                     encode_commit(transaction, manifest, false), console_peer());
        OBDUCK_CHECK_EQ(commit.status, static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
        OBDUCK_CHECK_EQ(human_detail_of(commit), std::string("STAGING_READ_FAILED"));
        OBDUCK_CHECK_EQ(device.activator.calls, 1);
        OBDUCK_CHECK_EQ(device.dispatcher->staging_active(), !examined);
        OBDUCK_CHECK_EQ(device.staging.has_record, !examined);
    }
}

OBDUCK_TEST(only_a_commit_that_activates_is_marked_for_the_transports_restart) {
    const std::vector<uint8_t> bundle(600, 0x6b);
    const DeviceState state = make_hub_state();
    const TransactionId transaction = make_transaction_id(0x73);
    const BundleManifest manifest = make_manifest(state, bundle, 2);

    // Through the dispatcher's own entry point, so the flag is observed where the transport
    // reads it: on the Reply that carries the commit response.
    const auto send_commit = [&](Dispatcher& dispatcher, uint32_t request_id) {
        UsbHeader header;
        header.message_type = static_cast<uint16_t>(MessageType::COMMIT_PROVISION);
        header.flags = FLAG_REQUEST;
        header.request_id = request_id;
        const std::vector<uint8_t> payload = encode_commit(transaction, manifest, false);
        header.payload_length = static_cast<uint32_t>(payload.size());
        std::vector<uint8_t> wire(MAX_WIRE_RECORD_SIZE, 0);
        wire.resize(encode_record(header, payload.data(), payload.size(), wire.data(), wire.size()));
        RecordReceiver receiver;
        ReceiveOutcome outcome;
        for (const uint8_t byte : wire) {
            const ReceiveOutcome stepped = receiver.push(byte);
            if (stepped.status != ReceiveStatus::NEED_MORE) {
                outcome = stepped;
            }
        }
        return dispatcher.handle(outcome, console_peer());
    };

    Fixture fixture;
    fixture.complete_hello();
    stage_bundle(fixture, transaction, manifest, bundle);

    const Dispatcher::Reply activated = send_commit(fixture.dispatcher(), 300);
    OBDUCK_CHECK(activated.has_record);
    OBDUCK_CHECK(activated.configuration_activated);
    // The wire says the same thing: a Console knows a reconnect is coming.
    RecordReceiver receiver;
    ReceiveOutcome outcome;
    for (std::size_t index = 0; index < activated.record_length; ++index) {
        const ReceiveOutcome stepped = receiver.push(activated.record[index]);
        if (stepped.status == ReceiveStatus::RECORD) {
            outcome = stepped;
        }
    }
    CommitProvisionResponse committed;
    OBDUCK_CHECK(decode_commit_provision_response(outcome.validation.payload,
                                                  outcome.validation.payload_length, committed));
    OBDUCK_CHECK(committed.reboot_required);
    OBDUCK_CHECK(!committed.already_active);

    const Dispatcher::Reply repeated = send_commit(fixture.dispatcher(), 301);
    OBDUCK_CHECK(repeated.has_record);
    OBDUCK_CHECK(!repeated.configuration_activated);

    // A refusal never asks for a restart either.
    const std::vector<uint8_t> second_bundle(100, 0x12);
    const TransactionId second = make_transaction_id(0x74);
    const BundleManifest second_manifest = make_manifest(state, second_bundle, 2);
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 305,
             encode_begin(second, second_manifest, false), console_peer());
    const Dispatcher::Reply incomplete = send_commit(fixture.dispatcher(), 306);
    OBDUCK_CHECK(incomplete.has_record);
    OBDUCK_CHECK(!incomplete.configuration_activated);
}

OBDUCK_TEST(the_registry_properties_match_the_shared_vector_file) {
    const JsonValue types = load_vector("usb_authority_v1.json").at("types");
    OBDUCK_CHECK(types.size() > 0);

    for (std::size_t index = 0; index < types.size(); ++index) {
        const JsonValue& entry = types.at(index);
        const std::string name = entry.at("name").as_string();
        const uint16_t message_type = static_cast<uint16_t>(entry.at("message_type").as_uint64());

        OBDUCK_CHECK_EQ(name + " registered", name + (is_registered_type(message_type)
                                                          ? " registered"
                                                          : " unregistered"));
        OBDUCK_CHECK_EQ(name + ":local_usb_only=" +
                            (is_local_usb_only(message_type) ? "true" : "false"),
                        name + ":local_usb_only=" +
                            (entry.at("local_usb_only").as_boolean() ? "true" : "false"));
        OBDUCK_CHECK_EQ(name + ":mutates=" +
                            (mutates_hub_state(message_type) ? "true" : "false"),
                        name + ":mutates=" +
                            (entry.at("mutates_hub_state").as_boolean() ? "true" : "false"));
        OBDUCK_CHECK_EQ(name + ":hub_only=" + (is_hub_only(message_type) ? "true" : "false"),
                        name + ":hub_only=" +
                            (entry.at("hub_only").as_boolean() ? "true" : "false"));
        OBDUCK_CHECK_EQ(name + ":g2=" +
                            (is_implemented_in_g2(message_type) ? "true" : "false"),
                        name + ":g2=" +
                            (entry.at("implemented_in_g2").as_boolean() ? "true" : "false"));

        // `served_by`: which device kinds serve the type. A Hub-only type is served by the
        // Hub, and the telemetry subscription by the receive-only Bridge too (D-069).
        const JsonValue& served_by = entry.at("served_by");
        const struct {
            const char* kind_name;
            uint32_t kind;
        } kinds[] = {{"hub", DEVICE_ROLE_HUB}, {"gauge", DEVICE_ROLE_GAUGE},
                     {"bridge", DEVICE_ROLE_BRIDGE}};
        std::size_t named = 0;
        for (const auto& kind : kinds) {
            bool listed = false;
            for (std::size_t item = 0; item < served_by.size(); ++item) {
                listed = listed || served_by.at(item).as_string() == kind.kind_name;
            }
            named = named + (listed ? 1 : 0);
            OBDUCK_CHECK_EQ(name + ":served_by_" + kind.kind_name + "=" +
                                (is_served_by(message_type, kind.kind) ? "true" : "false"),
                            name + ":served_by_" + kind.kind_name + "=" +
                                (listed ? "true" : "false"));
        }
        OBDUCK_CHECK_EQ(named, served_by.size());
        OBDUCK_CHECK_EQ(name + ":hub_only=" + (served_by.size() == 3 ? "false" : "true"),
                        name + ":hub_only=" +
                            (entry.at("hub_only").as_boolean() ? "true" : "false"));
    }
}

OBDUCK_TEST(every_authority_check_in_the_shared_corpus_is_answered_as_specified) {
    const JsonValue checks = load_vector("usb_authority_v1.json").at("checks");
    OBDUCK_CHECK(checks.size() > 0);

    for (std::size_t index = 0; index < checks.size(); ++index) {
        const JsonValue& entry = checks.at(index);
        const std::string name = entry.at("name").as_string();
        const TransportOrigin origin = entry.at("origin").as_string() == "radio"
                                           ? TransportOrigin::RADIO
                                           : TransportOrigin::LOCAL_USB;

        Fixture fixture(origin);
        fixture.complete_hello();

        const uint32_t revision_before = fixture.dispatcher().device().project_revision;
        const uint32_t state_before = fixture.dispatcher().device().state_revision;
        const bool staging_before = fixture.dispatcher().staging_active();
        const bool subscribed_before = fixture.dispatcher().telemetry_subscribed();

        PeerContext peer;
        peer.role = role_from_name(entry.at("peer_role").as_string());
        peer.transport_authenticated = entry.at("transport_authenticated").as_boolean();

        const Answer answer =
            exchange(fixture.dispatcher(),
                     static_cast<uint16_t>(entry.at("message_type").as_uint64()), 42, {}, peer);

        OBDUCK_CHECK_EQ(name + (answer.has_record ? " answered" : " was silent"),
                        name + " answered");
        OBDUCK_CHECK_EQ(name + ":status=" + std::to_string(answer.status),
                        name + ":status=" +
                            std::to_string(entry.at("expect").at("status").as_uint64()));
        OBDUCK_CHECK_EQ(name + ":detail=" + std::to_string(answer.detail),
                        name + ":detail=" +
                            std::to_string(entry.at("expect").at("detail_code").as_uint64()));

        if (!entry.at("expect").at("state_changed").as_boolean()) {
            OBDUCK_CHECK_EQ(name + " revision unchanged",
                            name + (fixture.dispatcher().device().project_revision ==
                                            revision_before
                                        ? " revision unchanged"
                                        : " revision CHANGED"));
            OBDUCK_CHECK_EQ(name + " state unchanged",
                            name + (fixture.dispatcher().device().state_revision == state_before
                                        ? " state unchanged"
                                        : " state CHANGED"));
            OBDUCK_CHECK_EQ(name + " staging unchanged",
                            name + (fixture.dispatcher().staging_active() == staging_before
                                        ? " staging unchanged"
                                        : " staging CHANGED"));
            OBDUCK_CHECK_EQ(name + " subscription unchanged",
                            name +
                                (fixture.dispatcher().telemetry_subscribed() ==
                                         subscribed_before
                                     ? " subscription unchanged"
                                     : " subscription CHANGED"));
        }
    }
}

OBDUCK_TEST(an_authenticated_gauge_is_refused_every_hub_mutation_in_the_registry) {
    // D-048 stated as a sweep rather than a list, so a type added to the registry later
    // cannot quietly become reachable from a Gauge.
    const JsonValue types = load_vector("usb_authority_v1.json").at("types");

    for (std::size_t index = 0; index < types.size(); ++index) {
        const JsonValue& entry = types.at(index);
        if (!entry.at("mutates_hub_state").as_boolean()) {
            continue;
        }
        const std::string name = entry.at("name").as_string();
        const uint16_t message_type =
            static_cast<uint16_t>(entry.at("message_type").as_uint64());

        for (const TransportOrigin origin :
             {TransportOrigin::LOCAL_USB, TransportOrigin::RADIO}) {
            Fixture fixture(origin);
            fixture.complete_hello();

            PeerContext gauge;
            gauge.role = PeerRole::GAUGE;
            gauge.transport_authenticated = true;  // valid pairwise key, and still refused

            const Answer answer =
                exchange(fixture.dispatcher(), message_type, 77, {}, gauge);
            OBDUCK_CHECK_EQ(name + ":status=" + std::to_string(answer.status),
                            name + ":status=" +
                                std::to_string(
                                    static_cast<uint32_t>(StatusCode::PERMISSION_DENIED)));
            OBDUCK_CHECK_EQ(name + " staging untouched",
                            name + (fixture.dispatcher().staging_active()
                                        ? " staging TOUCHED"
                                        : " staging untouched"));
        }
    }
}

// --- Hello negotiation -------------------------------------------------------

OBDUCK_TEST(hello_reports_identity_limits_and_the_supported_protocol_range) {
    Fixture fixture;
    const Answer answer = exchange(fixture.dispatcher(),
                                   static_cast<uint16_t>(MessageType::HELLO), 1,
                                   encode_payload_hello(), console_peer());
    OBDUCK_CHECK(answer.has_record);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.flags), static_cast<uint64_t>(FLAG_RESPONSE));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.request_id), static_cast<uint64_t>(1));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.status),
                    static_cast<uint64_t>(StatusCode::OK));

    HelloResponse response;
    OBDUCK_CHECK(decode_hello_response(answer.payload.data(), answer.payload.size(), response));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(response.device_kind),
                    static_cast<uint64_t>(DEVICE_ROLE_HUB));
    OBDUCK_CHECK(response.has_supported);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(response.supported.max_major),
                    static_cast<uint64_t>(PROTOCOL_MAJOR));
    OBDUCK_CHECK(response.has_limits);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(response.limits.max_record_payload),
                    static_cast<uint64_t>(MAX_PAYLOAD_SIZE));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(response.limits.max_provision_chunk),
                    static_cast<uint64_t>(MAX_PROVISION_CHUNK_BYTES));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(response.provisioning_state),
                    static_cast<uint64_t>(PROVISIONING_STATE_PROVISIONED));
    OBDUCK_CHECK(fixture.dispatcher().hello_completed());
}

OBDUCK_TEST(a_newer_minor_is_accepted_and_its_unknown_payload_fields_are_ignored) {
    Fixture fixture;
    // Same major, a minor the device has never heard of, and field 99 from a future revision
    // appended to the payload. Tag (99 << 3) | VARINT is a two-byte varint.
    std::vector<uint8_t> payload = encode_payload_hello();
    payload.push_back(0x98);
    payload.push_back(0x06);
    payload.push_back(0x7f);

    const Answer answer =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::HELLO), 2, payload,
                 console_peer(), PROTOCOL_MAJOR, FLAG_REQUEST, 9);
    OBDUCK_CHECK(answer.has_record);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.status),
                    static_cast<uint64_t>(StatusCode::OK));
    // The device answers with its own minor, which is how a Console learns the ceiling.
    HelloResponse response;
    OBDUCK_CHECK(decode_hello_response(answer.payload.data(), answer.payload.size(), response));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(response.supported.max_minor),
                    static_cast<uint64_t>(PROTOCOL_MINOR));
}

OBDUCK_TEST(an_unsupported_major_earns_a_hello_reply_and_nothing_else) {
    Fixture fixture;
    const Answer hello = exchange(fixture.dispatcher(),
                                  static_cast<uint16_t>(MessageType::HELLO), 5, {},
                                  console_peer(), 2);
    OBDUCK_CHECK(hello.has_record);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(hello.status),
                    static_cast<uint64_t>(StatusCode::UNSUPPORTED_MAJOR));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(hello.major), static_cast<uint64_t>(PROTOCOL_MAJOR));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(hello.message_type),
                    static_cast<uint64_t>(MessageType::HELLO));

    HelloResponse response;
    OBDUCK_CHECK(decode_hello_response(hello.payload.data(), hello.payload.size(), response));
    OBDUCK_CHECK(response.has_supported);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(response.supported.max_major),
                    static_cast<uint64_t>(PROTOCOL_MAJOR));
    // The record was never processed, so the negotiation gate did not open.
    OBDUCK_CHECK(!fixture.dispatcher().hello_completed());

    // Any other type under that major is discarded with no reply at all.
    const Answer other = exchange(fixture.dispatcher(),
                                  static_cast<uint16_t>(MessageType::GET_STATUS), 6, {},
                                  console_peer(), 2);
    OBDUCK_CHECK(!other.has_record);
}

OBDUCK_TEST(get_status_is_the_bootstrap_operation_and_needs_no_hello_first) {
    Fixture fixture;
    const Answer answer = exchange(fixture.dispatcher(),
                                   static_cast<uint16_t>(MessageType::GET_STATUS), 3, {},
                                   console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.status),
                    static_cast<uint64_t>(StatusCode::OK));

    GetStatusResponse response;
    OBDUCK_CHECK(
        decode_get_status_response(answer.payload.data(), answer.payload.size(), response));
    OBDUCK_CHECK(response.has_report);
    OBDUCK_CHECK(!response.telemetry_subscription_active);
}

OBDUCK_TEST(a_state_changing_request_before_hello_is_refused) {
    Fixture fixture;
    const Answer answer =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::SUBSCRIBE_TELEMETRY),
                 4, {}, console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.status),
                    static_cast<uint64_t>(StatusCode::WRONG_STATE));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.detail),
                    static_cast<uint64_t>(DetailCode::HELLO_REQUIRED));
    OBDUCK_CHECK(!fixture.dispatcher().telemetry_subscribed());
}

// --- request identity --------------------------------------------------------

OBDUCK_TEST(a_retry_with_an_identical_payload_returns_the_recorded_result) {
    Fixture fixture;
    fixture.complete_hello();

    const std::vector<uint8_t> bundle = bundle_bytes(64);
    const TransactionId transaction = make_transaction_id(0x30);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 1);
    const std::vector<uint8_t> payload = encode_begin(transaction, manifest, false);

    const Answer first = exchange(fixture.dispatcher(),
                                  static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 10,
                                  payload, console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(first.status),
                    static_cast<uint64_t>(StatusCode::OK));

    const Answer retry = exchange(fixture.dispatcher(),
                                  static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 10,
                                  payload, console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(retry.status),
                    static_cast<uint64_t>(StatusCode::OK));
    OBDUCK_CHECK_EQ(obduck::vectors::hex_from_bytes(retry.payload),
                    obduck::vectors::hex_from_bytes(first.payload));
}

OBDUCK_TEST(a_reused_request_id_with_a_different_payload_is_a_conflict) {
    Fixture fixture;
    fixture.complete_hello();

    const std::vector<uint8_t> bundle = bundle_bytes(64);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 1);

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 11,
             encode_begin(make_transaction_id(0x30), manifest, false), console_peer());

    const Answer conflict =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 11,
                 encode_begin(make_transaction_id(0x60), manifest, true), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(conflict.status),
                    static_cast<uint64_t>(StatusCode::REQUEST_ID_CONFLICT));
    // And the conflicting request applied nothing.
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().staged_next_offset()),
                    static_cast<uint64_t>(0));
}

// --- the provisioning transaction --------------------------------------------

OBDUCK_TEST(a_bundle_provisions_through_begin_chunk_status_and_commit) {
    Fixture fixture;
    fixture.complete_hello();

    const std::vector<uint8_t> bundle = bundle_bytes(2048);
    const TransactionId transaction = make_transaction_id(0x30);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 4);

    const Answer begin = exchange(fixture.dispatcher(),
                                  static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 20,
                                  encode_begin(transaction, manifest, false), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(begin.status), static_cast<uint64_t>(StatusCode::OK));

    BeginProvisionResponse begin_response;
    OBDUCK_CHECK(decode_begin_provision_response(begin.payload.data(), begin.payload.size(),
                                                 begin_response));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(begin_response.max_chunk_bytes),
                    static_cast<uint64_t>(MAX_PROVISION_CHUNK_BYTES));
    OBDUCK_CHECK(!begin_response.resumed);

    uint32_t request_id = 21;
    std::size_t offset = 0;
    while (offset < bundle.size()) {
        const std::size_t block = (bundle.size() - offset < MAX_PROVISION_CHUNK_BYTES)
                                      ? (bundle.size() - offset)
                                      : MAX_PROVISION_CHUNK_BYTES;
        const Answer chunk = exchange(
            fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
            request_id, encode_chunk(transaction, static_cast<uint32_t>(offset),
                                     bundle.data() + offset, block),
            console_peer());
        OBDUCK_CHECK_EQ(static_cast<uint64_t>(chunk.status),
                        static_cast<uint64_t>(StatusCode::OK));
        offset += block;
        ++request_id;
    }

    const Answer status =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::GET_PROVISION_STATUS),
                 30, {}, console_peer());
    GetProvisionStatusResponse status_response;
    OBDUCK_CHECK(decode_get_provision_status_response(
        status.payload.data(), status.payload.size(), status_response));
    OBDUCK_CHECK(status_response.transaction_active);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(status_response.next_offset),
                    static_cast<uint64_t>(bundle.size()));
    OBDUCK_CHECK(status_response.manifest_sha256.equals(manifest.sha256));

    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(0));

    const Answer commit = exchange(fixture.dispatcher(),
                                   static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 40,
                                   encode_commit(transaction, manifest, false), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit.status),
                    static_cast<uint64_t>(StatusCode::OK));

    CommitProvisionResponse commit_response;
    OBDUCK_CHECK(decode_commit_provision_response(commit.payload.data(), commit.payload.size(),
                                                  commit_response));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit_response.activated_project_revision),
                    static_cast<uint64_t>(4));
    OBDUCK_CHECK(!commit_response.already_active);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(4));
    OBDUCK_CHECK(!fixture.dispatcher().staging_active());

    // Commit of the already-active transaction is idempotent, on a fresh request id so the
    // result cache is not what is being measured.
    const Answer again = exchange(fixture.dispatcher(),
                                  static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 41,
                                  encode_commit(transaction, manifest, false), console_peer());
    CommitProvisionResponse again_response;
    OBDUCK_CHECK(decode_commit_provision_response(again.payload.data(), again.payload.size(),
                                                  again_response));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(again.status), static_cast<uint64_t>(StatusCode::OK));
    OBDUCK_CHECK(again_response.already_active);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(4));
}

OBDUCK_TEST(a_duplicate_chunk_is_idempotent_and_a_conflicting_overlap_fails) {
    Fixture fixture;
    fixture.complete_hello();

    const std::vector<uint8_t> bundle = bundle_bytes(256);
    const TransactionId transaction = make_transaction_id(0x30);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 1);
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 50,
             encode_begin(transaction, manifest, false), console_peer());

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
             51, encode_chunk(transaction, 0, bundle.data(), 128), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().staged_next_offset()),
                    static_cast<uint64_t>(128));

    // The same bytes at the same offset: the Console did not see the first answer.
    const Answer duplicate = exchange(
        fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 52,
        encode_chunk(transaction, 0, bundle.data(), 128), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(duplicate.status),
                    static_cast<uint64_t>(StatusCode::OK));
    WriteProvisionChunkResponse duplicate_response;
    OBDUCK_CHECK(decode_write_provision_chunk_response(
        duplicate.payload.data(), duplicate.payload.size(), duplicate_response));
    OBDUCK_CHECK(duplicate_response.duplicate_accepted);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(duplicate_response.next_offset),
                    static_cast<uint64_t>(128));

    // Different bytes at the same offset: two Consoles, or a corrupted retry. Refused.
    std::vector<uint8_t> altered(bundle.begin(), bundle.begin() + 128);
    altered[7] = static_cast<uint8_t>(altered[7] ^ 0xff);
    const Answer conflict = exchange(
        fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 53,
        encode_chunk(transaction, 0, altered.data(), altered.size()), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(conflict.status),
                    static_cast<uint64_t>(StatusCode::INTEGRITY_FAILED));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(conflict.detail),
                    static_cast<uint64_t>(DetailCode::OVERLAP_CONFLICT));

    // A gap is refused too: MVP accepts contiguous chunks only.
    const Answer gap = exchange(
        fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 54,
        encode_chunk(transaction, 200, bundle.data() + 200, 56), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(gap.status),
                    static_cast<uint64_t>(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(gap.detail),
                    static_cast<uint64_t>(DetailCode::NON_CONTIGUOUS_CHUNK));
}

OBDUCK_TEST(begin_refuses_a_wrong_target_a_rollback_and_an_oversized_bundle) {
    Fixture fixture;
    fixture.complete_hello();

    const std::vector<uint8_t> bundle = bundle_bytes(128);
    const TransactionId transaction = make_transaction_id(0x30);

    BundleManifest wrong_target = make_manifest(make_hub_state(), bundle, 1);
    uint8_t other_device[16];
    for (std::size_t index = 0; index < 16; ++index) {
        other_device[index] = static_cast<uint8_t>(0xf0 - index);
    }
    wrong_target.target_device_id.assign(other_device, sizeof(other_device));
    const Answer target = exchange(fixture.dispatcher(),
                                   static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 60,
                                   encode_begin(transaction, wrong_target, false),
                                   console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(target.status),
                    static_cast<uint64_t>(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(target.detail),
                    static_cast<uint64_t>(DetailCode::WRONG_TARGET));
    OBDUCK_CHECK(!fixture.dispatcher().staging_active());

    BundleManifest bad_format = make_manifest(make_hub_state(), bundle, 1);
    bad_format.bundle_format_version = 99;
    const Answer format = exchange(fixture.dispatcher(),
                                   static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 61,
                                   encode_begin(transaction, bad_format, false),
                                   console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(format.status),
                    static_cast<uint64_t>(StatusCode::UNSUPPORTED));

    BundleManifest too_big = make_manifest(make_hub_state(), bundle, 1);
    too_big.encoded_size = STAGING_CAPACITY + 1;
    const Answer space = exchange(fixture.dispatcher(),
                                  static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 62,
                                  encode_begin(transaction, too_big, false), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(space.status),
                    static_cast<uint64_t>(StatusCode::OUT_OF_SPACE));

    // Provision revision 4, then offer revision 3.
    const BundleManifest good = make_manifest(make_hub_state(), bundle, 4);
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 63,
             encode_begin(transaction, good, false), console_peer());
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
             64, encode_chunk(transaction, 0, bundle.data(), bundle.size()), console_peer());
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 65,
             encode_commit(transaction, good, false), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(4));

    const BundleManifest rollback = make_manifest(make_hub_state(), bundle, 3);
    const Answer old_revision =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 66,
                 encode_begin(make_transaction_id(0x70), rollback, false), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(old_revision.status),
                    static_cast<uint64_t>(StatusCode::WRONG_STATE));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(old_revision.detail),
                    static_cast<uint64_t>(DetailCode::ROLLBACK_REVISION));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(4));
}

OBDUCK_TEST(a_commit_whose_staged_bytes_do_not_match_the_manifest_hash_changes_nothing) {
    Fixture fixture;
    fixture.complete_hello();

    const std::vector<uint8_t> bundle = bundle_bytes(256);
    const TransactionId transaction = make_transaction_id(0x30);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 2);

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 70,
             encode_begin(transaction, manifest, false), console_peer());

    // Send the declared number of bytes, but not the declared bytes.
    std::vector<uint8_t> corrupted = bundle;
    corrupted[100] = static_cast<uint8_t>(corrupted[100] ^ 0x80);
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
             71, encode_chunk(transaction, 0, corrupted.data(), corrupted.size()),
             console_peer());

    const Answer commit = exchange(fixture.dispatcher(),
                                   static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 72,
                                   encode_commit(transaction, manifest, false), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit.status),
                    static_cast<uint64_t>(StatusCode::INTEGRITY_FAILED));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(0));
    OBDUCK_CHECK(fixture.dispatcher().device().active_bundle_sha256.empty());
}

OBDUCK_TEST(a_commit_naming_a_different_hash_than_the_manifest_is_refused) {
    Fixture fixture;
    fixture.complete_hello();

    const std::vector<uint8_t> bundle = bundle_bytes(128);
    const TransactionId transaction = make_transaction_id(0x30);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 2);

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 80,
             encode_begin(transaction, manifest, false), console_peer());
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
             81, encode_chunk(transaction, 0, bundle.data(), bundle.size()), console_peer());

    const Answer commit = exchange(fixture.dispatcher(),
                                   static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 82,
                                   encode_commit(transaction, manifest, true), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit.status),
                    static_cast<uint64_t>(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(0));
}

// docs/17 step 5: a commit is accepted only when the exact length and SHA-256 match, and the
// idempotent commit is of the already-active transaction/revision. Its transaction ID with
// another digest or size names other bytes, and with nothing staged nothing else can commit.
// usb_exchanges_v1.json's commit_refusals_that_leave_staging pins the same after a reboot; this
// is the same boot, before the restart docs/17 step 6 allows, which a corpus step cannot reach.
OBDUCK_TEST(the_idempotent_commit_checks_the_digest_and_the_size_in_the_boot_that_committed) {
    Fixture fixture;
    fixture.complete_hello();

    const std::vector<uint8_t> bundle = bundle_bytes(300);
    const TransactionId transaction = make_transaction_id(0x31);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 3);
    stage_bundle(fixture, transaction, manifest, bundle);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit_bundle(fixture, transaction, manifest).status),
                    static_cast<uint64_t>(StatusCode::OK));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(3));
    const int activations = fixture.activator().calls;

    const Answer another_digest = exchange(
        fixture.dispatcher(), static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 310,
        encode_commit(transaction, manifest, true), console_peer());
    OBDUCK_CHECK(another_digest.has_record);
    OBDUCK_CHECK(another_digest.status != static_cast<uint32_t>(StatusCode::OK));

    BundleManifest longer = manifest;
    longer.encoded_size = manifest.encoded_size + 1;
    const Answer another_size = exchange(
        fixture.dispatcher(), static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 311,
        encode_commit(transaction, longer, false), console_peer());
    OBDUCK_CHECK(another_size.has_record);
    OBDUCK_CHECK(another_size.status != static_cast<uint32_t>(StatusCode::OK));

    // Neither changed anything, and the commit that is the active one is still idempotent.
    OBDUCK_CHECK_EQ(fixture.activator().calls, activations);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(3));
    OBDUCK_CHECK(!fixture.dispatcher().staging_active());
    const Answer again = exchange(fixture.dispatcher(),
                                  static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 312,
                                  encode_commit(transaction, manifest, false), console_peer());
    CommitProvisionResponse again_response;
    OBDUCK_CHECK(decode_commit_provision_response(again.payload.data(), again.payload.size(),
                                                  again_response));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(again.status), static_cast<uint64_t>(StatusCode::OK));
    OBDUCK_CHECK(again_response.already_active);
}

OBDUCK_TEST(an_incomplete_bundle_cannot_be_committed) {
    Fixture fixture;
    fixture.complete_hello();

    const std::vector<uint8_t> bundle = bundle_bytes(256);
    const TransactionId transaction = make_transaction_id(0x30);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 2);

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 90,
             encode_begin(transaction, manifest, false), console_peer());
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
             91, encode_chunk(transaction, 0, bundle.data(), 100), console_peer());

    const Answer commit = exchange(fixture.dispatcher(),
                                   static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 92,
                                   encode_commit(transaction, manifest, false), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit.status),
                    static_cast<uint64_t>(StatusCode::WRONG_STATE));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit.detail),
                    static_cast<uint64_t>(DetailCode::INCOMPLETE_BUNDLE));
}

OBDUCK_TEST(cable_removal_before_commit_leaves_the_previous_configuration_active) {
    Fixture fixture;
    fixture.complete_hello();

    const std::vector<uint8_t> bundle = bundle_bytes(512);
    const TransactionId transaction = make_transaction_id(0x30);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 6);

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 100,
             encode_begin(transaction, manifest, false), console_peer());
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
             101, encode_chunk(transaction, 0, bundle.data(), 256), console_peer());

    // The cable comes out.
    fixture.dispatcher().connection_reset();
    OBDUCK_CHECK(!fixture.dispatcher().hello_completed());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(0));
    OBDUCK_CHECK(fixture.dispatcher().staging_active());

    // The Console reconnects and asks where it got to before resuming.
    fixture.complete_hello();
    const Answer status =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::GET_PROVISION_STATUS),
                 102, {}, console_peer());
    GetProvisionStatusResponse status_response;
    OBDUCK_CHECK(decode_get_provision_status_response(
        status.payload.data(), status.payload.size(), status_response));
    OBDUCK_CHECK(status_response.transaction_active);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(status_response.next_offset),
                    static_cast<uint64_t>(256));
    OBDUCK_CHECK(status_response.transaction_id.equals(transaction));

    // Resuming the same transaction continues rather than restarting.
    const Answer resume = exchange(fixture.dispatcher(),
                                   static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 103,
                                   encode_begin(transaction, manifest, false), console_peer());
    BeginProvisionResponse resume_response;
    OBDUCK_CHECK(decode_begin_provision_response(resume.payload.data(), resume.payload.size(),
                                                 resume_response));
    OBDUCK_CHECK(resume_response.resumed);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(resume_response.next_offset),
                    static_cast<uint64_t>(256));

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
             104, encode_chunk(transaction, 256, bundle.data() + 256, 256), console_peer());
    const Answer commit = exchange(fixture.dispatcher(),
                                   static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 105,
                                   encode_commit(transaction, manifest, false), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit.status), static_cast<uint64_t>(StatusCode::OK));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(6));
}

OBDUCK_TEST(a_second_transaction_needs_explicit_confirmation_and_abort_clears_only_its_own) {
    Fixture fixture;
    fixture.complete_hello();

    const std::vector<uint8_t> bundle = bundle_bytes(128);
    const TransactionId first = make_transaction_id(0x30);
    const TransactionId second = make_transaction_id(0x80);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 1);

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 110,
             encode_begin(first, manifest, false), console_peer());

    const Answer busy = exchange(fixture.dispatcher(),
                                 static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 111,
                                 encode_begin(second, manifest, false), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(busy.status), static_cast<uint64_t>(StatusCode::BUSY));

    // Aborting a transaction that is not the staged one must not clear the staged one.
    const Answer wrong_abort =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::ABORT_PROVISION), 112,
                 [&second]() {
                     AbortProvisionRequest request;
                     request.transaction_id = second;
                     uint8_t buffer[64] = {};
                     std::size_t length = 0;
                     encode_abort_provision_request(request, buffer, sizeof(buffer), length);
                     return std::vector<uint8_t>(buffer, buffer + length);
                 }(),
                 console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(wrong_abort.status),
                    static_cast<uint64_t>(StatusCode::OK));
    AbortProvisionResponse wrong_response;
    OBDUCK_CHECK(decode_abort_provision_response(wrong_abort.payload.data(),
                                                 wrong_abort.payload.size(), wrong_response));
    OBDUCK_CHECK(!wrong_response.staging_cleared);
    OBDUCK_CHECK(fixture.dispatcher().staging_active());

    // An explicitly confirmed replacement is accepted.
    const Answer replaced = exchange(fixture.dispatcher(),
                                     static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 113,
                                     encode_begin(second, manifest, true), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(replaced.status),
                    static_cast<uint64_t>(StatusCode::OK));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().staged_next_offset()),
                    static_cast<uint64_t>(0));
}

// --- telemetry subscription ---------------------------------------------------

OBDUCK_TEST(subscribe_grants_at_most_the_requested_rate_and_names_the_dictionary) {
    Fixture fixture;
    fixture.complete_hello();

    SubscribeTelemetryRequest request;
    request.requested_hz = 200;  // above the device's 50 Hz ceiling
    request.expected_dictionary_sha256 = make_hub_state().dictionary_sha256;
    uint8_t buffer[MAX_PROVISION_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    encode_subscribe_telemetry_request(request, buffer, sizeof(buffer), length);

    const Answer answer =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::SUBSCRIBE_TELEMETRY),
                 120, std::vector<uint8_t>(buffer, buffer + length), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.status), static_cast<uint64_t>(StatusCode::OK));

    SubscribeTelemetryResponse response;
    OBDUCK_CHECK(decode_subscribe_telemetry_response(answer.payload.data(),
                                                     answer.payload.size(), response));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(response.granted_hz), static_cast<uint64_t>(50));
    OBDUCK_CHECK(response.dictionary_sha256.equals(make_hub_state().dictionary_sha256));
    OBDUCK_CHECK(fixture.dispatcher().telemetry_subscribed());

    const Answer off =
        exchange(fixture.dispatcher(),
                 static_cast<uint16_t>(MessageType::UNSUBSCRIBE_TELEMETRY), 121, {},
                 console_peer());
    UnsubscribeTelemetryResponse off_response;
    OBDUCK_CHECK(decode_unsubscribe_telemetry_response(off.payload.data(), off.payload.size(),
                                                       off_response));
    OBDUCK_CHECK(off_response.was_subscribed);
    OBDUCK_CHECK(!fixture.dispatcher().telemetry_subscribed());

    // Idempotent: unsubscribing again is not an error.
    const Answer again =
        exchange(fixture.dispatcher(),
                 static_cast<uint16_t>(MessageType::UNSUBSCRIBE_TELEMETRY), 122, {},
                 console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(again.status), static_cast<uint64_t>(StatusCode::OK));
}

OBDUCK_TEST(subscribe_refuses_a_console_that_expects_a_different_dictionary) {
    Fixture fixture;
    fixture.complete_hello();

    SubscribeTelemetryRequest request;
    request.requested_hz = 20;
    uint8_t other[32];
    for (std::size_t index = 0; index < 32; ++index) {
        other[index] = static_cast<uint8_t>(0xff - index);
    }
    request.expected_dictionary_sha256.assign(other, sizeof(other));
    uint8_t buffer[MAX_PROVISION_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    encode_subscribe_telemetry_request(request, buffer, sizeof(buffer), length);

    const Answer answer =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::SUBSCRIBE_TELEMETRY),
                 130, std::vector<uint8_t>(buffer, buffer + length), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.status),
                    static_cast<uint64_t>(StatusCode::INTEGRITY_FAILED));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.detail),
                    static_cast<uint64_t>(DetailCode::DICTIONARY_MISMATCH));
    OBDUCK_CHECK(!fixture.dispatcher().telemetry_subscribed());
}

// --- the receive-only Bridge (D-069) ---------------------------------------------------------

namespace {

std::vector<uint8_t> encode_subscribe(uint32_t hz) {
    SubscribeTelemetryRequest request;
    request.requested_hz = hz;
    uint8_t buffer[MAX_PROVISION_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    encode_subscribe_telemetry_request(request, buffer, sizeof(buffer), length);
    return std::vector<uint8_t>(buffer, buffer + length);
}

TelemetryEvent one_signal_event(float value) {
    TelemetryEvent event;
    event.monotonic_us = 1234;
    event.signal_count = 1;
    event.signals[0].slot = 0;
    event.signals[0].value = value;
    event.signals[0].valid = true;
    event.age_count = 1;
    event.ages[0].acquisition_group = 0;
    event.ages[0].age_ms = 5;
    return event;
}

class FixedStatus : public StatusSource {
public:
    LiveStatus live_status() const override {
        return live;
    }
    LiveStatus live;
};

}  // namespace

OBDUCK_TEST(a_bridge_serves_the_telemetry_subscription_the_hub_serves) {
    // D-069: the Bridge answers SubscribeTelemetry and TelemetryEvent from the Hub's radio
    // broadcast, exactly the messages the Hub serves over direct USB.
    Fixture fixture(TransportOrigin::LOCAL_USB, DEVICE_ROLE_BRIDGE);
    fixture.complete_hello();

    const Answer answer =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::SUBSCRIBE_TELEMETRY),
                 160, encode_subscribe(20), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.status), static_cast<uint64_t>(StatusCode::OK));
    OBDUCK_CHECK(fixture.dispatcher().telemetry_subscribed());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().granted_hz()), uint64_t{20});

    fixture.dispatcher().telemetry().publish(one_signal_event(42.0f));
    std::vector<uint8_t> record(MAX_WIRE_RECORD_SIZE, 0);
    OBDUCK_CHECK(fixture.dispatcher().build_telemetry_event_record(record.data(), record.size()) > 0);

    const Answer off =
        exchange(fixture.dispatcher(),
                 static_cast<uint16_t>(MessageType::UNSUBSCRIBE_TELEMETRY), 161, {},
                 console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(off.status), static_cast<uint64_t>(StatusCode::OK));
    OBDUCK_CHECK(!fixture.dispatcher().telemetry_subscribed());
}

OBDUCK_TEST(a_bridge_refuses_execute_command_and_changes_nothing) {
    // D-069: ExecuteCommand exists in MVP only on the Hub's direct USB dispatcher (D-047). The
    // Bridge relays no command, so it refuses one as it refuses every other Hub-only type.
    Fixture fixture(TransportOrigin::LOCAL_USB, DEVICE_ROLE_BRIDGE);
    fixture.complete_hello();

    const uint16_t refused[] = {static_cast<uint16_t>(MessageType::EXECUTE_COMMAND),
                                static_cast<uint16_t>(MessageType::GET_CAN_MODE),
                                static_cast<uint16_t>(MessageType::SET_CAN_MODE),
                                static_cast<uint16_t>(MessageType::LIST_LOGS)};
    uint32_t request_id = 170;
    for (const uint16_t type : refused) {
        const std::vector<uint8_t> payload = {0x0a, 0x02, 0x08, 0x01};
        const Answer answer = exchange(fixture.dispatcher(), type, request_id, payload, console_peer());
        request_id = request_id + 1;
        OBDUCK_CHECK_EQ(std::to_string(type) + ":" + std::to_string(answer.status) + "/" +
                            std::to_string(answer.detail),
                        std::to_string(type) + ":" +
                            std::to_string(static_cast<uint32_t>(StatusCode::UNSUPPORTED)) + "/" +
                            std::to_string(static_cast<uint32_t>(DetailCode::HUB_ONLY)));
    }
    OBDUCK_CHECK(!fixture.dispatcher().telemetry_subscribed());
    OBDUCK_CHECK(!fixture.dispatcher().staging_active());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().state_revision), uint64_t{0});
}

OBDUCK_TEST(a_gauge_still_refuses_the_telemetry_subscription) {
    // The Bridge exception is the Bridge's. A Gauge serves no live telemetry over USB.
    Fixture fixture(TransportOrigin::LOCAL_USB, DEVICE_ROLE_GAUGE);
    fixture.complete_hello();
    const Answer answer =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::SUBSCRIBE_TELEMETRY),
                 180, encode_subscribe(20), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.status),
                    static_cast<uint64_t>(StatusCode::UNSUPPORTED));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.detail), static_cast<uint64_t>(DetailCode::HUB_ONLY));
}

OBDUCK_TEST(get_status_reports_the_live_state_the_application_supplies) {
    // Whether RT is flowing is known only after boot, by the radio, not by the dispatcher.
    FixedStatus status;
    status.live.streaming = true;
    status.live.configuration_fault = true;
    status.live.uptime_us = 987654321ull;
    Fixture fixture(TransportOrigin::LOCAL_USB, DEVICE_ROLE_BRIDGE, true, true, &status);

    const Answer answer = exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::GET_STATUS),
                                   190, {}, console_peer());
    GetStatusResponse response;
    OBDUCK_CHECK(decode_get_status_response(answer.payload.data(), answer.payload.size(), response));
    OBDUCK_CHECK(response.report.streaming);
    OBDUCK_CHECK(response.report.configuration_fault);
    OBDUCK_CHECK_EQ(response.report.uptime_us, uint64_t{987654321ull});

    status.live.streaming = false;
    status.live.configuration_fault = false;
    const Answer later = exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::GET_STATUS),
                                  191, {}, console_peer());
    GetStatusResponse later_response;
    OBDUCK_CHECK(decode_get_status_response(later.payload.data(), later.payload.size(), later_response));
    OBDUCK_CHECK(!later_response.report.streaming);
    OBDUCK_CHECK(!later_response.report.configuration_fault);
}

OBDUCK_TEST(a_reconnect_discards_a_pending_event_from_the_consumer_side) {
    // The producer is the radio task and keeps running across a reconnect, so the reset must
    // be something the consumer may do while the producer publishes: take and discard.
    Fixture fixture(TransportOrigin::LOCAL_USB, DEVICE_ROLE_BRIDGE);
    fixture.complete_hello();
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::SUBSCRIBE_TELEMETRY), 200,
             encode_subscribe(20), console_peer());
    fixture.dispatcher().telemetry().publish(one_signal_event(1.0f));
    const uint32_t published = fixture.dispatcher().telemetry().published_total();

    fixture.dispatcher().connection_reset();
    OBDUCK_CHECK(!fixture.dispatcher().telemetry().pending());
    OBDUCK_CHECK_EQ(fixture.dispatcher().telemetry().published_total(), published);

    fixture.complete_hello();
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::SUBSCRIBE_TELEMETRY), 201,
             encode_subscribe(20), console_peer());
    std::vector<uint8_t> record(MAX_WIRE_RECORD_SIZE, 0);
    OBDUCK_CHECK_EQ(fixture.dispatcher().build_telemetry_event_record(record.data(), record.size()),
                    std::size_t{0});
    fixture.dispatcher().telemetry().publish(one_signal_event(2.0f));
    OBDUCK_CHECK(fixture.dispatcher().build_telemetry_event_record(record.data(), record.size()) > 0);
}

OBDUCK_TEST(a_gauge_answers_unsupported_for_a_hub_only_type_rather_than_pretending) {
    Fixture fixture(TransportOrigin::LOCAL_USB, DEVICE_ROLE_GAUGE);
    fixture.complete_hello();

    const Answer answer =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::GET_CAN_MODE), 140,
                 {}, console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.status),
                    static_cast<uint64_t>(StatusCode::UNSUPPORTED));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.detail),
                    static_cast<uint64_t>(DetailCode::HUB_ONLY));
}

OBDUCK_TEST(a_response_or_event_arriving_at_a_device_is_dropped_without_a_reply) {
    Fixture fixture;
    fixture.complete_hello();
    const Answer response_in =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::GET_STATUS), 150, {},
                 console_peer(), PROTOCOL_MAJOR, FLAG_RESPONSE);
    OBDUCK_CHECK(!response_in.has_record);

    const Answer event_in =
        exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::TELEMETRY_EVENT), 0,
                 {}, console_peer(), PROTOCOL_MAJOR, FLAG_EVENT);
    OBDUCK_CHECK(!event_in.has_record);
}


// --- the commit path hands activation to the provisioning component (D-068) ---------------

OBDUCK_TEST(a_commit_hands_the_activator_exactly_the_staged_bytes) {
    Fixture fixture;
    fixture.complete_hello();
    const std::vector<uint8_t> bundle = bundle_bytes(2048);
    const TransactionId transaction = make_transaction_id(0x51);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 4);
    stage_bundle(fixture, transaction, manifest, bundle);

    const Answer commit = commit_bundle(fixture, transaction, manifest);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit.status), static_cast<uint64_t>(StatusCode::OK));
    OBDUCK_CHECK_EQ(fixture.activator().calls, 1);
    OBDUCK_CHECK(fixture.activator().staged_read_ok);
    OBDUCK_CHECK(fixture.activator().staged == bundle);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.activator().revision), static_cast<uint64_t>(4));
}

OBDUCK_TEST(an_activator_refusal_reaches_the_console_with_its_reason_and_changes_nothing) {
    Fixture fixture;
    fixture.complete_hello();
    ActivationResult refusal;
    refusal.activated = false;
    refusal.status = StatusCode::INVALID_ARGUMENT;
    refusal.detail_code = static_cast<uint32_t>(DetailCode::BUNDLE_CONTENT_INVALID);
    refusal.reason = "CHANNEL_INVALID";
    fixture.activator().result = refusal;

    const std::vector<uint8_t> bundle = bundle_bytes(1500);
    const TransactionId transaction = make_transaction_id(0x52);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 4);
    stage_bundle(fixture, transaction, manifest, bundle);

    const Answer commit = commit_bundle(fixture, transaction, manifest);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit.status),
                    static_cast<uint64_t>(StatusCode::INVALID_ARGUMENT));
    ResponseStatus preamble;
    OBDUCK_CHECK(decode_response_preamble(commit.payload.data(), commit.payload.size(), preamble));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(preamble.detail_code),
                    static_cast<uint64_t>(DetailCode::BUNDLE_CONTENT_INVALID));
    // The operator is told which rule, not just that something failed.
    OBDUCK_CHECK(preamble.human_detail.equals("CHANNEL_INVALID"));

    // Nothing moved, and the dead transaction is not left looking committable.
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(0));
    OBDUCK_CHECK(!fixture.dispatcher().staging_active());
}

OBDUCK_TEST(a_build_without_an_activator_refuses_to_commit_rather_than_pretending) {
    Fixture fixture(TransportOrigin::LOCAL_USB, DEVICE_ROLE_HUB, false);
    fixture.complete_hello();
    const std::vector<uint8_t> bundle = bundle_bytes(1024);
    const TransactionId transaction = make_transaction_id(0x53);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 4);
    stage_bundle(fixture, transaction, manifest, bundle);

    const Answer commit = commit_bundle(fixture, transaction, manifest);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit.status),
                    static_cast<uint64_t>(StatusCode::UNSUPPORTED));
    ResponseStatus preamble;
    OBDUCK_CHECK(decode_response_preamble(commit.payload.data(), commit.payload.size(), preamble));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(preamble.detail_code),
                    static_cast<uint64_t>(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().device().project_revision),
                    static_cast<uint64_t>(0));
}

OBDUCK_TEST(a_first_provisioning_adopts_the_stable_id_it_was_assigned) {
    // A factory-fresh device has no stable ID: the Console assigns one (MVP.md). Until this
    // commit, Hello kept reporting none for the rest of the boot.
    Fixture fixture(TransportOrigin::LOCAL_USB, DEVICE_ROLE_HUB, true, false);
    fixture.complete_hello();
    OBDUCK_CHECK(fixture.dispatcher().device().device_id.empty());

    const std::vector<uint8_t> bundle = bundle_bytes(1024);
    const TransactionId transaction = make_transaction_id(0x54);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 4);
    stage_bundle(fixture, transaction, manifest, bundle);

    const Answer commit = commit_bundle(fixture, transaction, manifest);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(commit.status), static_cast<uint64_t>(StatusCode::OK));
    OBDUCK_CHECK(fixture.dispatcher().device().device_id.equals(manifest.target_device_id));
}

OBDUCK_TEST(the_detail_registry_agrees_with_the_authority_corpus_in_both_directions) {
    // The Console checks its registry against usb_authority_v1.json; until now the firmware did
    // not, so its enum could drift unseen. Every name here must be in the file with the same
    // value, and the file must hold no name this list lacks.
    struct Entry {
        const char* name;
        DetailCode value;
    };
    const Entry entries[] = {
        {"NONE", DetailCode::NONE},
        {"LOCAL_USB_ONLY", DetailCode::LOCAL_USB_ONLY},
        {"GAUGE_MAY_NOT_MUTATE", DetailCode::GAUGE_MAY_NOT_MUTATE},
        {"HUB_ONLY", DetailCode::HUB_ONLY},
        {"NOT_IMPLEMENTED_IN_THIS_BUILD", DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD},
        {"HELLO_REQUIRED", DetailCode::HELLO_REQUIRED},
        {"MALFORMED_PAYLOAD", DetailCode::MALFORMED_PAYLOAD},
        {"WRONG_TARGET", DetailCode::WRONG_TARGET},
        {"UNSUPPORTED_BUNDLE_FORMAT", DetailCode::UNSUPPORTED_BUNDLE_FORMAT},
        {"ROLLBACK_REVISION", DetailCode::ROLLBACK_REVISION},
        {"BUNDLE_TOO_LARGE", DetailCode::BUNDLE_TOO_LARGE},
        {"TRANSACTION_BUSY", DetailCode::TRANSACTION_BUSY},
        {"NO_TRANSACTION", DetailCode::NO_TRANSACTION},
        {"TRANSACTION_MISMATCH", DetailCode::TRANSACTION_MISMATCH},
        {"NON_CONTIGUOUS_CHUNK", DetailCode::NON_CONTIGUOUS_CHUNK},
        {"OVERLAP_CONFLICT", DetailCode::OVERLAP_CONFLICT},
        {"INCOMPLETE_BUNDLE", DetailCode::INCOMPLETE_BUNDLE},
        {"DIGEST_MISMATCH", DetailCode::DIGEST_MISMATCH},
        {"DECLARED_SIZE_MISMATCH", DetailCode::DECLARED_SIZE_MISMATCH},
        {"DICTIONARY_MISMATCH", DetailCode::DICTIONARY_MISMATCH},
        {"RATE_REQUIRED", DetailCode::RATE_REQUIRED},
        {"INVALID_IDENTIFIER", DetailCode::INVALID_IDENTIFIER},
        {"UNKNOWN_MESSAGE_TYPE", DetailCode::UNKNOWN_MESSAGE_TYPE},
        {"BUNDLE_CONTENT_INVALID", DetailCode::BUNDLE_CONTENT_INVALID},
        {"CONFIGURATION_STORE_FAILED", DetailCode::CONFIGURATION_STORE_FAILED},
        {"OBJECT_TYPE_UNSUPPORTED", DetailCode::OBJECT_TYPE_UNSUPPORTED},
        {"NOT_PROVISIONED", DetailCode::NOT_PROVISIONED},
        {"DISPLAY_UNAVAILABLE", DetailCode::DISPLAY_UNAVAILABLE},
        {"ENVELOPE_AUTH_FAILED", DetailCode::ENVELOPE_AUTH_FAILED},
        {"CHALLENGE_UNKNOWN", DetailCode::CHALLENGE_UNKNOWN},
        {"CHALLENGE_EXPIRED", DetailCode::CHALLENGE_EXPIRED},
        {"DEADLINE_EXPIRED", DetailCode::DEADLINE_EXPIRED},
        {"DEADLINE_TOO_FAR", DetailCode::DEADLINE_TOO_FAR},
        {"STATE_REVISION_MISMATCH", DetailCode::STATE_REVISION_MISMATCH},
        {"REVISION_CONFLICT", DetailCode::REVISION_CONFLICT},
        {"TRANSACTION_CONFLICT", DetailCode::TRANSACTION_CONFLICT},
        {"MEMBER_CONFLICT", DetailCode::MEMBER_CONFLICT},
        {"BASE_CONFIGURATION_MISMATCH", DetailCode::BASE_CONFIGURATION_MISMATCH},
        {"ALREADY_APPLIED", DetailCode::ALREADY_APPLIED},
        {"JOIN_PROOF_INVALID", DetailCode::JOIN_PROOF_INVALID},
    };
    const JsonValue codes = load_vector("usb_authority_v1.json").at("detail_codes");
    for (const Entry& entry : entries) {
        OBDUCK_CHECK(codes.has(entry.name));
        OBDUCK_CHECK_EQ(std::string(entry.name) + "=" + std::to_string(codes.at(entry.name).as_uint64()),
                        std::string(entry.name) + "=" + std::to_string(static_cast<uint32_t>(entry.value)));
    }
    OBDUCK_CHECK_EQ(codes.size(), sizeof(entries) / sizeof(entries[0]));
}

// --- D-090: one status and detail for each refusal ------------------------------------------

namespace {

TransactionId short_transaction_id() {
    TransactionId id;
    const uint8_t bytes[15] = {0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
                               0x49, 0x4a, 0x4b, 0x4c, 0x4d, 0x4e, 0x4f};
    id.assign(bytes, sizeof(bytes));
    return id;
}

std::vector<uint8_t> encode_abort(const TransactionId& transaction) {
    AbortProvisionRequest request;
    request.transaction_id = transaction;
    uint8_t buffer[64] = {};
    std::size_t length = 0;
    encode_abort_provision_request(request, buffer, sizeof(buffer), length);
    return std::vector<uint8_t>(buffer, buffer + length);
}

void check_refusal(const Answer& answer, StatusCode status, DetailCode detail) {
    OBDUCK_CHECK(answer.has_record);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.status), static_cast<uint64_t>(status));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(answer.detail), static_cast<uint64_t>(detail));
}

Answer begin_with(Fixture& fixture, uint32_t request_id, const BundleManifest& manifest) {
    return exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION),
                    request_id, encode_begin(make_transaction_id(0x30), manifest, false),
                    console_peer());
}

}  // namespace

OBDUCK_TEST(a_chunk_naming_no_transaction_is_not_found_and_a_short_id_is_an_invalid_identifier) {
    Fixture fixture;
    fixture.complete_hello();
    const std::vector<uint8_t> bundle = bundle_bytes(256);
    const TransactionId transaction = make_transaction_id(0x30);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 2);

    // C1: nothing staged is NOT_FOUND, as a commit answers it.
    check_refusal(exchange(fixture.dispatcher(),
                           static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 140,
                           encode_chunk(transaction, 0, bundle.data(), 100), console_peer()),
                  StatusCode::NOT_FOUND, DetailCode::NO_TRANSACTION);

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 141,
             encode_begin(transaction, manifest, false), console_peer());
    OBDUCK_CHECK(fixture.dispatcher().staging_active());

    // C2, K1 and abort: an identifier of the wrong length is INVALID_IDENTIFIER, and staging
    // stays as it was.
    check_refusal(exchange(fixture.dispatcher(),
                           static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 142,
                           encode_chunk(short_transaction_id(), 0, bundle.data(), 100),
                           console_peer()),
                  StatusCode::INVALID_ARGUMENT, DetailCode::INVALID_IDENTIFIER);
    check_refusal(exchange(fixture.dispatcher(),
                           static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 143,
                           encode_commit(short_transaction_id(), manifest, false),
                           console_peer()),
                  StatusCode::INVALID_ARGUMENT, DetailCode::INVALID_IDENTIFIER);
    check_refusal(exchange(fixture.dispatcher(),
                           static_cast<uint16_t>(MessageType::ABORT_PROVISION), 144,
                           encode_abort(short_transaction_id()), console_peer()),
                  StatusCode::INVALID_ARGUMENT, DetailCode::INVALID_IDENTIFIER);
    OBDUCK_CHECK(fixture.dispatcher().staging_active());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().staged_next_offset()), 0ull);

    // C3: another 16-byte transaction is still TRANSACTION_MISMATCH.
    check_refusal(exchange(fixture.dispatcher(),
                           static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 145,
                           encode_chunk(make_transaction_id(0x80), 0, bundle.data(), 100),
                           console_peer()),
                  StatusCode::NOT_FOUND, DetailCode::TRANSACTION_MISMATCH);
}

OBDUCK_TEST(a_commit_naming_another_size_is_a_size_mismatch_before_it_is_incomplete) {
    Fixture fixture;
    fixture.complete_hello();
    const std::vector<uint8_t> bundle = bundle_bytes(256);
    const TransactionId transaction = make_transaction_id(0x30);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 2);
    BundleManifest other_size = manifest;
    other_size.encoded_size = manifest.encoded_size + 1;

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 150,
             encode_begin(transaction, manifest, false), console_peer());
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
             151, encode_chunk(transaction, 0, bundle.data(), 100), console_peer());

    // K4 before K5: the transfer is incomplete too, but the request is wrong whatever it holds.
    check_refusal(exchange(fixture.dispatcher(),
                           static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 152,
                           encode_commit(transaction, other_size, false), console_peer()),
                  StatusCode::INVALID_ARGUMENT, DetailCode::DECLARED_SIZE_MISMATCH);
    check_refusal(exchange(fixture.dispatcher(),
                           static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 153,
                           encode_commit(transaction, manifest, false), console_peer()),
                  StatusCode::WRONG_STATE, DetailCode::INCOMPLETE_BUNDLE);

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
             154, encode_chunk(transaction, 100, bundle.data() + 100, 156), console_peer());
    // Complete now: the code no longer tells the Console to resume a finished transfer.
    check_refusal(exchange(fixture.dispatcher(),
                           static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 155,
                           encode_commit(transaction, other_size, false), console_peer()),
                  StatusCode::INVALID_ARGUMENT, DetailCode::DECLARED_SIZE_MISMATCH);
    OBDUCK_CHECK(fixture.dispatcher().staging_active());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(fixture.dispatcher().staged_next_offset()), 256ull);
}

OBDUCK_TEST(begin_refuses_short_ids_other_hardware_and_a_zero_size_before_any_byte) {
    const std::vector<uint8_t> bundle = bundle_bytes(128);
    const uint8_t fifteen[15] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

    // B3, on a factory device too: it used to accept a short target and refuse it at commit,
    // after the whole transfer.
    for (const bool assigned : {true, false}) {
        Fixture fixture(TransportOrigin::LOCAL_USB, DEVICE_ROLE_HUB, true, assigned);
        fixture.complete_hello();
        BundleManifest short_target = make_manifest(make_hub_state(), bundle, 1);
        short_target.target_device_id.assign(fifteen, sizeof(fifteen));
        check_refusal(begin_with(fixture, 160, short_target), StatusCode::INVALID_ARGUMENT,
                      DetailCode::INVALID_IDENTIFIER);
        BundleManifest short_project = make_manifest(make_hub_state(), bundle, 1);
        short_project.project_id.assign(fifteen, sizeof(fifteen));
        check_refusal(begin_with(fixture, 161, short_project), StatusCode::INVALID_ARGUMENT,
                      DetailCode::INVALID_IDENTIFIER);
        OBDUCK_CHECK(!fixture.dispatcher().staging_active());
    }

    Fixture fixture;
    fixture.complete_hello();
    // B6: the hardware string is checked at Begin, not only after the transfer.
    BundleManifest other_hardware = make_manifest(make_hub_state(), bundle, 1);
    other_hardware.target_hardware.assign("esp32s3-gauge-1.43");
    check_refusal(begin_with(fixture, 162, other_hardware), StatusCode::INVALID_ARGUMENT,
                  DetailCode::WRONG_TARGET);
    // B9: a zero size is a malformed manifest, not a bundle too large.
    BundleManifest empty = make_manifest(make_hub_state(), bundle, 1);
    empty.encoded_size = 0;
    check_refusal(begin_with(fixture, 163, empty), StatusCode::INVALID_ARGUMENT,
                  DetailCode::MALFORMED_PAYLOAD);
    OBDUCK_CHECK(!fixture.dispatcher().staging_active());
    check_refusal(begin_with(fixture, 164, make_manifest(make_hub_state(), bundle, 1)),
                  StatusCode::OK, DetailCode::NONE);
}

OBDUCK_TEST(a_device_without_a_valid_configuration_refuses_a_subscription) {
    // S3, invariant 1: a factory or faulted device has nothing to decode against.
    for (int variant = 0; variant < 2; ++variant) {
        DispatcherConfig config;
        MemoryStagingStore<STAGING_CAPACITY> staging;
        config.origin = TransportOrigin::LOCAL_USB;
        config.device = make_hub_state();
        config.staging = &staging;
        if (variant == 0) {
            config.device.project_id.clear();
            config.device.device_id.clear();
        } else {
            config.device.configuration_fault = true;
        }
        Dispatcher dispatcher(config);
        exchange(dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1, encode_payload_hello(),
                 console_peer());
        check_refusal(exchange(dispatcher,
                               static_cast<uint16_t>(MessageType::SUBSCRIBE_TELEMETRY), 170,
                               encode_subscribe(10), console_peer()),
                      StatusCode::WRONG_STATE, DetailCode::NONE);
        OBDUCK_CHECK(!dispatcher.telemetry_subscribed());
        // Naming a dictionary changes nothing: a device that holds none has none to mismatch.
        SubscribeTelemetryRequest named;
        named.requested_hz = 10;
        named.expected_dictionary_sha256 = make_hub_state().dictionary_sha256;
        uint8_t buffer[MAX_PROVISION_REQUEST_ENCODED] = {};
        std::size_t length = 0;
        OBDUCK_CHECK(encode_subscribe_telemetry_request(named, buffer, sizeof(buffer), length));
        check_refusal(exchange(dispatcher,
                               static_cast<uint16_t>(MessageType::SUBSCRIBE_TELEMETRY), 172,
                               std::vector<uint8_t>(buffer, buffer + length), console_peer()),
                      StatusCode::WRONG_STATE, DetailCode::NONE);
        // S1 still comes first.
        check_refusal(exchange(dispatcher,
                               static_cast<uint16_t>(MessageType::SUBSCRIBE_TELEMETRY), 171,
                               encode_subscribe(0), console_peer()),
                      StatusCode::INVALID_ARGUMENT, DetailCode::RATE_REQUIRED);
    }
}

OBDUCK_TEST(hello_carries_a_hardware_string_as_long_as_a_bundle_names) {
    // D-093: one value, one size. Hello's hardware string is the bundle's, 32 characters.
    const char* const hardware = "esp32s3-hub-rev-b-0123456789abcd";
    DispatcherConfig config;
    config.device = make_hub_state();
    OBDUCK_CHECK(config.device.hardware_revision.assign(hardware));
    Dispatcher dispatcher(config);
    const Answer answer = exchange(dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1,
                                   encode_payload_hello(), console_peer());
    HelloResponse response;
    OBDUCK_CHECK(decode_hello_response(answer.payload.data(), answer.payload.size(), response));
    OBDUCK_CHECK_EQ(std::string(response.hardware_revision.data(),
                                response.hardware_revision.length()),
                    std::string(hardware));
}

// --- D-090 part 5: what the per-connection cache records ------------------------------------

namespace {

Answer abort_for(Fixture& fixture, uint32_t request_id, uint8_t seed) {
    return exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::ABORT_PROVISION),
                    request_id, encode_abort(make_transaction_id(seed)), console_peer());
}

BeginProvisionResponse begun(const Answer& answer) {
    BeginProvisionResponse response;
    if (!decode_begin_provision_response(answer.payload.data(), answer.payload.size(),
                                         response)) {
        obduck::test::report_failure(__FILE__, __LINE__, "a BeginProvision answer that decodes");
    }
    return response;
}

}  // namespace

OBDUCK_TEST(a_dispatcher_refusal_is_not_recorded_so_the_same_request_runs_after_hello) {
    // The pre-Hello HELLO_REQUIRED changed nothing. Recorded, it would answer the post-Hello
    // retry of the same request ID and payload, and the request would never run.
    Fixture fixture;
    const std::vector<uint8_t> bundle = bundle_bytes(64);
    const TransactionId transaction = make_transaction_id(0x30);
    const std::vector<uint8_t> payload =
        encode_begin(transaction, make_manifest(make_hub_state(), bundle, 1), false);

    check_refusal(exchange(fixture.dispatcher(),
                           static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 20, payload,
                           console_peer()),
                  StatusCode::WRONG_STATE, DetailCode::HELLO_REQUIRED);
    fixture.complete_hello();
    const Answer ran = exchange(fixture.dispatcher(),
                                static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 20, payload,
                                console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(ran.status), static_cast<uint64_t>(StatusCode::OK));
    OBDUCK_CHECK(fixture.dispatcher().staging_active());
}

OBDUCK_TEST(a_handler_refusal_is_recorded_so_the_same_request_replays_it_byte_for_byte) {
    // The handler ran and refused: INCOMPLETE_BUNDLE is the commit's own answer, not a gate in
    // front of it. Recorded, the same request ID and payload replay it even once the bundle is
    // complete, where running the commit again would activate the configuration.
    Fixture fixture;
    fixture.complete_hello();
    const std::vector<uint8_t> bundle = bundle_bytes(256);
    const TransactionId transaction = make_transaction_id(0x30);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 2);
    const std::vector<uint8_t> commit_payload = encode_commit(transaction, manifest, false);

    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 40,
             encode_begin(transaction, manifest, false), console_peer());
    exchange(fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK),
             41, encode_chunk(transaction, 0, bundle.data(), 100), console_peer());
    const Answer refused = exchange(fixture.dispatcher(),
                                    static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 42,
                                    commit_payload, console_peer());
    check_refusal(refused, StatusCode::WRONG_STATE, DetailCode::INCOMPLETE_BUNDLE);

    // The rest of the bundle arrives: the commit would now succeed if it ran.
    const Answer rest = exchange(
        fixture.dispatcher(), static_cast<uint16_t>(MessageType::WRITE_PROVISION_CHUNK), 43,
        encode_chunk(transaction, 100, bundle.data() + 100, bundle.size() - 100), console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(rest.status), static_cast<uint64_t>(StatusCode::OK));

    const Answer replayed = exchange(fixture.dispatcher(),
                                     static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 42,
                                     commit_payload, console_peer());
    OBDUCK_CHECK_EQ(obduck::vectors::hex_from_bytes(replayed.payload),
                    obduck::vectors::hex_from_bytes(refused.payload));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(replayed.request_id), static_cast<uint64_t>(42));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(replayed.flags), static_cast<uint64_t>(refused.flags));
    check_refusal(replayed, StatusCode::WRONG_STATE, DetailCode::INCOMPLETE_BUNDLE);
    OBDUCK_CHECK(fixture.dispatcher().staging_active());

    // A new request ID runs the commit.
    const Answer committed = exchange(fixture.dispatcher(),
                                      static_cast<uint16_t>(MessageType::COMMIT_PROVISION), 44,
                                      commit_payload, console_peer());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(committed.status),
                    static_cast<uint64_t>(StatusCode::OK));
}

OBDUCK_TEST(a_conflict_leaves_the_recorded_entry_in_place) {
    Fixture fixture;
    fixture.complete_hello();
    const std::vector<uint8_t> bundle = bundle_bytes(64);
    const BundleManifest manifest = make_manifest(make_hub_state(), bundle, 1);
    const std::vector<uint8_t> first_payload =
        encode_begin(make_transaction_id(0x30), manifest, false);

    const Answer first = exchange(fixture.dispatcher(),
                                  static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 21,
                                  first_payload, console_peer());
    OBDUCK_CHECK(!begun(first).resumed);

    // Another payload under the same ID, then another type: both conflict, and neither is
    // recorded in the first one's place.
    check_refusal(exchange(fixture.dispatcher(),
                           static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 21,
                           encode_begin(make_transaction_id(0x60), manifest, true),
                           console_peer()),
                  StatusCode::REQUEST_ID_CONFLICT, DetailCode::NONE);
    check_refusal(abort_for(fixture, 21, 0x30), StatusCode::REQUEST_ID_CONFLICT, DetailCode::NONE);

    // The first request again is answered from its entry, byte for byte: resumed false, where
    // running it again would resume.
    const Answer replayed = exchange(fixture.dispatcher(),
                                     static_cast<uint16_t>(MessageType::BEGIN_PROVISION), 21,
                                     first_payload, console_peer());
    OBDUCK_CHECK_EQ(obduck::vectors::hex_from_bytes(replayed.payload),
                    obduck::vectors::hex_from_bytes(first.payload));
    OBDUCK_CHECK(!begun(replayed).resumed);
    OBDUCK_CHECK(fixture.dispatcher().staging_active());
}

OBDUCK_TEST(the_cache_holds_four_answers_and_evicts_the_oldest_first) {
    // An entry is present when another payload under its ID conflicts, which records nothing;
    // absent when that request runs. Each answered abort takes one entry.
    Fixture fixture;
    fixture.complete_hello();
    for (uint32_t request_id = 30; request_id < 34; request_id = request_id + 1) {
        OBDUCK_CHECK_EQ(static_cast<uint64_t>(abort_for(fixture, request_id, 0x40).status),
                        static_cast<uint64_t>(StatusCode::OK));
    }
    // Four answers: all four held.
    for (uint32_t request_id = 30; request_id < 34; request_id = request_id + 1) {
        check_refusal(abort_for(fixture, request_id, 0x50), StatusCode::REQUEST_ID_CONFLICT,
                      DetailCode::NONE);
    }

    // A fifth evicts the oldest, 30, and only it.
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(abort_for(fixture, 34, 0x40).status),
                    static_cast<uint64_t>(StatusCode::OK));
    for (uint32_t request_id = 31; request_id < 35; request_id = request_id + 1) {
        check_refusal(abort_for(fixture, request_id, 0x50), StatusCode::REQUEST_ID_CONFLICT,
                      DetailCode::NONE);
    }
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(abort_for(fixture, 30, 0x50).status),
                    static_cast<uint64_t>(StatusCode::OK));

    // That answer took the next entry, evicting 31, now the oldest.
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(abort_for(fixture, 31, 0x50).status),
                    static_cast<uint64_t>(StatusCode::OK));
}
