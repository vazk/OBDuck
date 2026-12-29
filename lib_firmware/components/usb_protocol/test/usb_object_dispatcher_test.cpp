// The object transfer's handlers, 0x0060 to 0x0065, and IdentifyGauge (D-094), against fakes
// of the three object seams.
//
// docs/17 § Object transfer and layout install is what is pinned: Begin's refusals in their
// order with nothing staged before all pass, the chunk rules at the advertised size, D-085 on
// what a refused commit keeps, the restart flag on exactly the commit that activates, and the
// family answered not-implemented by a build without an object service. The activator here
// judges nothing; it reports what the test tells it to, and records what it was handed, which
// is what lets a test say the dispatcher never activated without a complete, verified
// transfer. The real activator is display_bundle's; the real staging slot, object_store's.

#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/memory_object_staging_store.hpp"
#include "obduck/usb_protocol/object_messages.hpp"
#include "obduck/usb_protocol/object_service.hpp"

#include "usb_test_support.hpp"

#include "obduck_test.hpp"

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

using namespace obduck::usb_protocol;  // NOLINT: a test of one component's whole surface

using obduck::usb_protocol::test_support::feed_stream;

namespace {

constexpr std::size_t OBJECT_CAPACITY = 9414;
const char* const HARDWARE = "waveshare-amoled-143";

// A deterministic stand-in for SHA-256: what is under test is that a commit whose staged bytes
// do not hash to the manifest's digest is refused, not the strength of the hash.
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

Sha256 digest_of(const std::vector<uint8_t>& data) {
    TestDigest digest;
    digest.reset();
    digest.update(data.data(), data.size());
    uint8_t out[32];
    digest.finish(out);
    Sha256 sha;
    sha.assign(out, sizeof(out));
    return sha;
}

// Accepts display bundles, format 2, up to MAX_DISPLAY_BUNDLE_BYTES, on the CO5300 panel,
// unless a test says otherwise.
class FakeStatus : public ObjectStatusSource {
public:
    FakeStatus() {
        status.supported_formats[0] = SUPPORTED_DISPLAY_BUNDLE_FORMAT;
        status.supported_format_count = 1;
        status.max_encoded_bytes = MAX_DISPLAY_BUNDLE_BYTES;
        status.boot_outcome = OBJECT_BOOT_OUTCOME_NONE;
        status.has_display = true;
        status.display_profile = DISPLAY_PROFILE_WAVESHARE_143_CO5300;
        status.built_in_layout = true;
    }

    bool accepts(uint32_t object_type) const override {
        return object_type == OBJECT_TYPE_DISPLAY_BUNDLE;
    }

    void object_status(uint32_t object_type, ObjectStatus& out) const override {
        (void)object_type;
        out = status;
    }

    ObjectStatus status;
};

// Records what it was handed and answers as told. On an activation it remembers the object, so
// matches_active() and a later already_active answer behave as the real one's would.
class FakeActivator : public ObjectActivator {
public:
    ObjectActivationResult activate(const ObjectStagingStore& staging, std::size_t length,
                                    const ObjectManifest& manifest) override {
        calls = calls + 1;
        staged.assign(length, 0);
        staged_read_ok = length == 0 || staging.read(0, staged.data(), length);
        if (active_present && manifest.sha256.equals(active_sha256) &&
            manifest.encoded_size == active_size) {
            ObjectActivationResult same;
            same.already_active = true;
            return same;
        }
        if (result.activated) {
            activations = activations + 1;
            active_present = true;
            active_sha256 = manifest.sha256;
            active_size = manifest.encoded_size;
        }
        return result;
    }

    bool matches_active(const Sha256& sha256, uint64_t encoded_size) const override {
        return active_present && sha256.equals(active_sha256) && encoded_size == active_size;
    }

    static ObjectActivationResult accepted() {
        ObjectActivationResult result;
        result.activated = true;
        return result;
    }

    static ObjectActivationResult refused(StatusCode status, DetailCode detail,
                                          const char* reason, bool bytes_examined = true) {
        ObjectActivationResult result;
        result.status = status;
        result.detail_code = static_cast<uint32_t>(detail);
        result.reason = reason;
        result.bytes_examined = bytes_examined;
        return result;
    }

    ObjectActivationResult result = accepted();
    int calls = 0;
    int activations = 0;
    std::vector<uint8_t> staged;
    bool staged_read_ok = false;
    bool active_present = false;
    Sha256 active_sha256;
    uint64_t active_size = 0;
};

class FakeIdentify : public IdentifyTarget {
public:
    bool identify(uint32_t duration_ms) override {
        calls = calls + 1;
        last_duration_ms = duration_ms;
        return panel_running;
    }

    bool panel_running = true;
    int calls = 0;
    uint32_t last_duration_ms = 0;
};

// An object staging slot that can fail on demand and keeps its transaction across a "reboot",
// the shape object_store's flash slot has. That store has its own suite; this pins what the
// dispatcher does with the seam.
class ScriptedObjectStaging : public ObjectStagingStore {
public:
    std::size_t capacity() const override {
        return bytes.size();
    }

    bool clear() override {
        clears = clears + 1;
        if (fail_clear) {
            return false;
        }
        std::fill(bytes.begin(), bytes.end(), 0);
        has_record = false;
        return true;
    }

    bool write(std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (fail_write || offset + length > bytes.size()) {
            return false;
        }
        std::copy(data, data + length, bytes.begin() + static_cast<std::ptrdiff_t>(offset));
        writes = writes + 1;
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
                          const ObjectManifest& manifest) override {
        opens = opens + 1;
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

    bool recover_transaction(StagedObjectTransaction& out) const override {
        if (!has_record) {
            return false;
        }
        out = record;
        return true;
    }

    std::vector<uint8_t> bytes = std::vector<uint8_t>(OBJECT_CAPACITY, 0);
    StagedObjectTransaction record;
    bool has_record = false;
    bool fail_open = false;
    bool fail_write = false;
    bool fail_progress = false;
    bool fail_clear = false;
    bool fail_read = false;
    int opens = 0;
    int writes = 0;
    int clears = 0;
};

struct Answer {
    bool has_record = false;
    uint16_t message_type = 0;
    uint32_t request_id = 0;
    uint32_t status = 0;
    uint32_t detail = 0;
    std::string human_detail;
    std::vector<uint8_t> payload;
    bool configuration_activated = false;
    bool object_activated = false;
};

// One request through a real receiver byte by byte, and its reply decoded the same way.
Answer exchange(Dispatcher& dispatcher, uint16_t message_type, uint32_t request_id,
                const std::vector<uint8_t>& payload, PeerRole role = PeerRole::CONSOLE) {
    UsbHeader header;
    header.message_type = message_type;
    header.flags = FLAG_REQUEST;
    header.request_id = request_id;
    header.payload_length = static_cast<uint32_t>(payload.size());
    std::vector<uint8_t> wire(MAX_WIRE_RECORD_SIZE, 0);
    wire.resize(encode_record(header, payload.empty() ? nullptr : payload.data(), payload.size(),
                              wire.data(), wire.size()));

    RecordReceiver receiver;
    ReceiveOutcome request;
    for (const uint8_t byte : wire) {
        const ReceiveOutcome outcome = receiver.push(byte);
        if (outcome.status != ReceiveStatus::NEED_MORE) {
            request = outcome;
        }
    }
    PeerContext peer;
    peer.role = role;
    peer.transport_authenticated = true;
    const Dispatcher::Reply reply = dispatcher.handle(request, peer);

    Answer answer;
    if (!reply.has_record) {
        return answer;
    }
    answer.configuration_activated = reply.configuration_activated;
    answer.object_activated = reply.object_activated;
    RecordReceiver reply_receiver;
    const auto fed =
        feed_stream(reply_receiver, std::vector<uint8_t>(reply.record, reply.record + reply.record_length));
    if (fed.records.size() != 1) {
        return answer;
    }
    const ValidationResult& validation = fed.outcomes.at(0).validation;
    answer.has_record = true;
    answer.message_type = validation.header.message_type;
    answer.request_id = validation.header.request_id;
    answer.payload.assign(validation.payload, validation.payload + validation.payload_length);
    ResponseStatus preamble;
    if (decode_response_preamble(answer.payload.data(), answer.payload.size(), preamble)) {
        answer.status = preamble.status;
        answer.detail = preamble.detail_code;
        answer.human_detail.assign(preamble.human_detail.data(), preamble.human_detail.length());
    }
    return answer;
}

uint16_t type_of(MessageType type) {
    return static_cast<uint16_t>(type);
}

uint32_t code(StatusCode status) {
    return static_cast<uint32_t>(status);
}

uint32_t code(DetailCode detail) {
    return static_cast<uint32_t>(detail);
}

DeviceId gauge_id() {
    uint8_t bytes[16];
    for (std::size_t index = 0; index < 16; ++index) {
        bytes[index] = static_cast<uint8_t>(0xc0 + index);
    }
    DeviceId id;
    id.assign(bytes, sizeof(bytes));
    return id;
}

DeviceState gauge_state() {
    DeviceState state;
    state.kind = DEVICE_ROLE_GAUGE;
    state.hardware_revision.assign(HARDWARE);
    state.firmware_version.assign("0.1.0+test");
    state.device_id = gauge_id();
    uint8_t project[16];
    for (std::size_t index = 0; index < 16; ++index) {
        project[index] = static_cast<uint8_t>(0xa0 + index);
    }
    state.project_id.assign(project, sizeof(project));
    state.project_revision = 3;
    return state;
}

TransactionId transaction(uint8_t seed) {
    uint8_t bytes[16];
    for (std::size_t index = 0; index < 16; ++index) {
        bytes[index] = static_cast<uint8_t>(seed + index);
    }
    TransactionId id;
    id.assign(bytes, sizeof(bytes));
    return id;
}

std::vector<uint8_t> object_bytes(std::size_t length, uint8_t seed) {
    std::vector<uint8_t> bytes(length, 0);
    for (std::size_t index = 0; index < length; ++index) {
        bytes[index] = static_cast<uint8_t>((index * 13 + seed) & 0xff);
    }
    return bytes;
}

ObjectManifest manifest_for(const std::vector<uint8_t>& bytes) {
    ObjectManifest manifest;
    manifest.sha256 = digest_of(bytes);
    manifest.object_id.assign(manifest.sha256.data(), manifest.sha256.length());
    manifest.object_type = OBJECT_TYPE_DISPLAY_BUNDLE;
    manifest.target_device_id = gauge_id();
    manifest.target_hw.assign(HARDWARE);
    manifest.format_version = SUPPORTED_DISPLAY_BUNDLE_FORMAT;
    manifest.encoded_size = bytes.size();
    manifest.decoded_size_limit = bytes.size();
    return manifest;
}

template <typename Message, typename Encoder>
std::vector<uint8_t> encoded(const Message& message, Encoder encoder) {
    std::vector<uint8_t> buffer(MAX_OBJECT_REQUEST_ENCODED, 0);
    std::size_t length = 0;
    if (!encoder(message, buffer.data(), buffer.size(), length)) {
        return std::vector<uint8_t>();
    }
    buffer.resize(length);
    return buffer;
}

std::vector<uint8_t> begin_payload(const TransactionId& id, const ObjectManifest& manifest,
                                   bool with_manifest = true) {
    BeginObjectTransferRequest request;
    request.transaction_id = id;
    request.has_manifest = with_manifest;
    request.manifest = manifest;
    return encoded(request, encode_begin_object_transfer_request);
}

std::vector<uint8_t> chunk_payload(const TransactionId& id, uint32_t offset,
                                   const uint8_t* data, std::size_t length) {
    WriteObjectChunkRequest request;
    request.transaction_id = id;
    request.offset = offset;
    request.data.assign(data, length);
    return encoded(request, encode_write_object_chunk_request);
}

std::vector<uint8_t> commit_payload(const TransactionId& id, const Sha256& sha, uint64_t size) {
    CommitObjectTransferRequest request;
    request.transaction_id = id;
    request.sha256 = sha;
    request.encoded_size = size;
    return encoded(request, encode_commit_object_transfer_request);
}

std::vector<uint8_t> abort_payload(const TransactionId& id) {
    AbortObjectTransferRequest request;
    request.transaction_id = id;
    return encoded(request, encode_abort_object_transfer_request);
}

std::vector<uint8_t> status_payload(uint32_t object_type) {
    GetObjectStatusRequest request;
    request.object_type = object_type;
    return encoded(request, encode_get_object_status_request);
}

std::vector<uint8_t> identify_payload(uint32_t duration_ms) {
    IdentifyGaugeRequest request;
    request.duration_ms = duration_ms;
    return encoded(request, encode_identify_gauge_request);
}

std::vector<uint8_t> hello_payload() {
    HelloRequest request;
    request.console_protocol_major = PROTOCOL_MAJOR;
    request.console_version.assign("0.1.0");
    uint8_t buffer[MAX_HELLO_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    encode_hello_request(request, buffer, sizeof(buffer), length);
    return std::vector<uint8_t>(buffer, buffer + length);
}

// A Gauge with the object family: the fakes above, a provisioning staging slot of its own, and
// a dispatcher that can be rebuilt over the same objects as a reboot rebuilds it.
class Gauge {
public:
    explicit Gauge(const DeviceState& state = gauge_state(), bool with_objects = true,
                   bool with_identify = true, uint32_t chunk_bytes = MAX_OBJECT_CHUNK_BYTES)
        : state_(state),
          with_objects_(with_objects),
          with_identify_(with_identify),
          chunk_bytes_(chunk_bytes) {
        reboot();
    }

    void reboot() {
        DispatcherConfig config;
        config.origin = TransportOrigin::LOCAL_USB;
        config.device = state_;
        config.staging = &provision_staging;
        config.digest = &digest;
        if (with_objects_) {
            config.objects.staging = &staging;
            config.objects.activator = &activator;
            config.objects.status = &status;
        }
        if (with_identify_) {
            config.objects.identify = &identify;
        }
        config.max_object_chunk_bytes = chunk_bytes_;
        dispatcher.reset(new Dispatcher(config));
    }

    Answer hello() {
        return exchange(*dispatcher, type_of(MessageType::HELLO), 1, hello_payload());
    }

    Answer begin(const TransactionId& id, const ObjectManifest& manifest) {
        return exchange(*dispatcher, type_of(MessageType::BEGIN_OBJECT_TRANSFER), next_id(),
                        begin_payload(id, manifest));
    }

    Answer chunk(const TransactionId& id, uint32_t offset, const std::vector<uint8_t>& bytes,
                 std::size_t length) {
        return exchange(*dispatcher, type_of(MessageType::WRITE_OBJECT_CHUNK), next_id(),
                        chunk_payload(id, offset, bytes.data() + offset, length));
    }

    // Every chunk of `bytes`, `size` at a time.
    void stage(const TransactionId& id, const std::vector<uint8_t>& bytes, std::size_t size) {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const std::size_t length = std::min(size, bytes.size() - offset);
            chunk(id, static_cast<uint32_t>(offset), bytes, length);
            offset += length;
        }
    }

    Answer commit(const TransactionId& id, const Sha256& sha, uint64_t size) {
        return exchange(*dispatcher, type_of(MessageType::COMMIT_OBJECT_TRANSFER), next_id(),
                        commit_payload(id, sha, size));
    }

    Answer abort(const TransactionId& id) {
        return exchange(*dispatcher, type_of(MessageType::ABORT_OBJECT_TRANSFER), next_id(),
                        abort_payload(id));
    }

    Answer transfer_status() {
        return exchange(*dispatcher, type_of(MessageType::GET_OBJECT_TRANSFER_STATUS), next_id(),
                        {});
    }

    Answer object_status(uint32_t object_type = OBJECT_TYPE_DISPLAY_BUNDLE) {
        return exchange(*dispatcher, type_of(MessageType::GET_OBJECT_STATUS), next_id(),
                        status_payload(object_type));
    }

    Answer identify_for(uint32_t duration_ms) {
        return exchange(*dispatcher, type_of(MessageType::IDENTIFY_GAUGE), next_id(),
                        identify_payload(duration_ms));
    }

    uint32_t next_id() {
        request_id_ = request_id_ + 1;
        return request_id_;
    }

    ScriptedObjectStaging staging;
    MemoryStagingStore<4096> provision_staging;
    TestDigest digest;
    FakeActivator activator;
    FakeStatus status;
    FakeIdentify identify;
    std::unique_ptr<Dispatcher> dispatcher;

private:
    DeviceState state_;
    bool with_objects_ = true;
    bool with_identify_ = true;
    uint32_t chunk_bytes_ = MAX_OBJECT_CHUNK_BYTES;
    uint32_t request_id_ = 100;
};

const MessageType OBJECT_FAMILY[] = {
    MessageType::BEGIN_OBJECT_TRANSFER,      MessageType::WRITE_OBJECT_CHUNK,
    MessageType::GET_OBJECT_TRANSFER_STATUS, MessageType::COMMIT_OBJECT_TRANSFER,
    MessageType::ABORT_OBJECT_TRANSFER,      MessageType::GET_OBJECT_STATUS,
    MessageType::IDENTIFY_GAUGE};

}  // namespace

// --- which builds serve the family ----------------------------------------------------------

OBDUCK_TEST(a_build_without_an_object_service_answers_all_seven_types_not_implemented) {
    for (const uint32_t kind : {DEVICE_ROLE_HUB, DEVICE_ROLE_BRIDGE, DEVICE_ROLE_GAUGE}) {
        DeviceState state = gauge_state();
        state.kind = kind;
        Gauge device(state, false, false);
        device.hello();
        for (const MessageType type : OBJECT_FAMILY) {
            const Answer answer = exchange(*device.dispatcher, type_of(type), 9, {});
            OBDUCK_CHECK(answer.has_record);
            OBDUCK_CHECK_EQ(answer.status, code(StatusCode::UNSUPPORTED));
            OBDUCK_CHECK_EQ(answer.detail, code(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
        }
        OBDUCK_CHECK_EQ(device.staging.opens, 0);
    }
}

OBDUCK_TEST(identify_without_an_identify_target_is_not_implemented_and_the_family_still_runs) {
    Gauge device(gauge_state(), true, false);
    device.hello();
    const Answer identify = device.identify_for(1000);
    OBDUCK_CHECK_EQ(identify.status, code(StatusCode::UNSUPPORTED));
    OBDUCK_CHECK_EQ(identify.detail, code(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
    OBDUCK_CHECK_EQ(device.object_status().status, code(StatusCode::OK));
}

OBDUCK_TEST(every_object_type_and_identify_is_refused_local_usb_only_on_a_radio_dispatcher) {
    // A radio-facing Gauge dispatcher with the whole family wired: still refused before the
    // payload is read, and nothing is staged.
    ScriptedObjectStaging staging;
    FakeActivator activator;
    FakeStatus status;
    FakeIdentify identify;
    DispatcherConfig config;
    config.origin = TransportOrigin::RADIO;
    config.device = gauge_state();
    config.objects.staging = &staging;
    config.objects.activator = &activator;
    config.objects.status = &status;
    config.objects.identify = &identify;
    Dispatcher dispatcher(config);
    const std::vector<uint8_t> bytes = object_bytes(100, 1);
    for (const MessageType type : OBJECT_FAMILY) {
        const Answer answer = exchange(dispatcher, type_of(type), 9,
                                       begin_payload(transaction(0x10), manifest_for(bytes)));
        OBDUCK_CHECK_EQ(answer.status, code(StatusCode::PERMISSION_DENIED));
        OBDUCK_CHECK_EQ(answer.detail, code(DetailCode::LOCAL_USB_ONLY));
    }
    OBDUCK_CHECK_EQ(staging.opens, 0);
    OBDUCK_CHECK_EQ(identify.calls, 0);
}

OBDUCK_TEST(the_state_changing_object_requests_need_hello_and_are_refused_to_a_gauge_peer) {
    Gauge device;
    const std::vector<uint8_t> bytes = object_bytes(100, 1);
    const Answer early = device.begin(transaction(0x10), manifest_for(bytes));
    OBDUCK_CHECK_EQ(early.status, code(StatusCode::WRONG_STATE));
    OBDUCK_CHECK_EQ(early.detail, code(DetailCode::HELLO_REQUIRED));
    // The queries are not gated.
    OBDUCK_CHECK_EQ(device.object_status().status, code(StatusCode::OK));
    OBDUCK_CHECK_EQ(device.transfer_status().status, code(StatusCode::OK));

    device.hello();
    const Answer gauge_peer =
        exchange(*device.dispatcher, type_of(MessageType::BEGIN_OBJECT_TRANSFER), 50,
                 begin_payload(transaction(0x10), manifest_for(bytes)), PeerRole::GAUGE);
    OBDUCK_CHECK_EQ(gauge_peer.status, code(StatusCode::PERMISSION_DENIED));
    OBDUCK_CHECK_EQ(gauge_peer.detail, code(DetailCode::GAUGE_MAY_NOT_MUTATE));
    OBDUCK_CHECK_EQ(device.staging.opens, 0);
}

// --- a whole install ------------------------------------------------------------------------

OBDUCK_TEST(an_object_installs_through_begin_chunks_status_and_commit_and_asks_for_one_restart) {
    Gauge device;
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(2567, 7);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x10);

    const Answer begin = device.begin(id, manifest);
    OBDUCK_CHECK_EQ(begin.status, code(StatusCode::OK));
    BeginObjectTransferResponse begun;
    OBDUCK_CHECK(decode_begin_object_transfer_response(begin.payload.data(), begin.payload.size(),
                                                       begun));
    OBDUCK_CHECK(begun.transaction_id.equals(id));
    OBDUCK_CHECK_EQ(begun.next_offset, 0u);
    OBDUCK_CHECK_EQ(begun.max_chunk_bytes, static_cast<uint32_t>(MAX_OBJECT_CHUNK_BYTES));
    OBDUCK_CHECK(!begun.resumed);

    device.stage(id, bytes, MAX_OBJECT_CHUNK_BYTES);
    const Answer status = device.transfer_status();
    GetObjectTransferStatusResponse staged;
    OBDUCK_CHECK(decode_get_object_transfer_status_response(status.payload.data(),
                                                            status.payload.size(), staged));
    OBDUCK_CHECK(staged.transaction_active);
    OBDUCK_CHECK(staged.transaction_id.equals(id));
    OBDUCK_CHECK_EQ(staged.object_type, OBJECT_TYPE_DISPLAY_BUNDLE);
    OBDUCK_CHECK(staged.manifest_sha256.equals(manifest.sha256));
    OBDUCK_CHECK_EQ(staged.next_offset, 2567u);
    OBDUCK_CHECK_EQ(staged.declared_size, static_cast<uint64_t>(2567));

    const Answer commit = device.commit(id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(commit.status, code(StatusCode::OK));
    OBDUCK_CHECK(commit.configuration_activated);
    OBDUCK_CHECK(commit.object_activated);
    CommitObjectTransferResponse committed;
    OBDUCK_CHECK(decode_commit_object_transfer_response(commit.payload.data(),
                                                        commit.payload.size(), committed));
    OBDUCK_CHECK_EQ(committed.object_type, OBJECT_TYPE_DISPLAY_BUNDLE);
    OBDUCK_CHECK(committed.active_sha256.equals(manifest.sha256));
    OBDUCK_CHECK(committed.reboot_required);
    OBDUCK_CHECK(!committed.already_active);

    // The activator saw exactly the staged bytes, once, and staging is gone.
    OBDUCK_CHECK_EQ(device.activator.calls, 1);
    OBDUCK_CHECK(device.activator.staged_read_ok);
    OBDUCK_CHECK(device.activator.staged == bytes);
    OBDUCK_CHECK(!device.dispatcher->object_staging_active());
    OBDUCK_CHECK(!device.staging.has_record);
}

OBDUCK_TEST(a_repeated_commit_is_answered_already_active_and_never_restarts_again) {
    Gauge device;
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(164, 3);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x10);
    device.begin(id, manifest);
    device.stage(id, bytes, MAX_OBJECT_CHUNK_BYTES);

    const std::vector<uint8_t> commit = commit_payload(id, manifest.sha256, manifest.encoded_size);
    const Answer first =
        exchange(*device.dispatcher, type_of(MessageType::COMMIT_OBJECT_TRANSFER), 500, commit);
    OBDUCK_CHECK(first.configuration_activated);

    // The same request again on this connection: the recorded answer, no second activation.
    const Answer replay =
        exchange(*device.dispatcher, type_of(MessageType::COMMIT_OBJECT_TRANSFER), 500, commit);
    OBDUCK_CHECK(replay.payload == first.payload);
    OBDUCK_CHECK(!replay.configuration_activated);

    // After the restart: nothing staged, the request names the active object.
    device.reboot();
    device.hello();
    const Answer again = device.commit(id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(again.status, code(StatusCode::OK));
    OBDUCK_CHECK(!again.configuration_activated);
    CommitObjectTransferResponse repeated;
    OBDUCK_CHECK(decode_commit_object_transfer_response(again.payload.data(), again.payload.size(),
                                                        repeated));
    OBDUCK_CHECK(repeated.already_active);
    OBDUCK_CHECK(!repeated.reboot_required);
    OBDUCK_CHECK(repeated.active_sha256.equals(manifest.sha256));
    OBDUCK_CHECK_EQ(repeated.object_type, OBJECT_TYPE_DISPLAY_BUNDLE);

    // Staged bytes equal to the active object: OK, already active, no restart, staging dropped.
    const TransactionId second = transaction(0x20);
    device.begin(second, manifest);
    device.stage(second, bytes, MAX_OBJECT_CHUNK_BYTES);
    const Answer same = device.commit(second, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(same.status, code(StatusCode::OK));
    OBDUCK_CHECK(!same.configuration_activated);
    CommitObjectTransferResponse same_response;
    OBDUCK_CHECK(decode_commit_object_transfer_response(same.payload.data(), same.payload.size(),
                                                        same_response));
    OBDUCK_CHECK(same_response.already_active);
    OBDUCK_CHECK(!same_response.reboot_required);
    OBDUCK_CHECK(!device.dispatcher->object_staging_active());
    OBDUCK_CHECK_EQ(device.activator.activations, 1);

    // A commit naming another object with nothing staged is NO_TRANSACTION.
    const Answer other = device.commit(id, digest_of(object_bytes(10, 9)), 10);
    OBDUCK_CHECK_EQ(other.status, code(StatusCode::NOT_FOUND));
    OBDUCK_CHECK_EQ(other.detail, code(DetailCode::NO_TRANSACTION));
}

// --- BeginObjectTransfer's refusals -----------------------------------------------------------

namespace {

struct BeginCase {
    const char* name;
    StatusCode status;
    DetailCode detail;
};

// One Begin against a fresh Gauge, built from `state` and `status`, with the manifest altered.
template <typename Alter>
void expect_begin_refused(const BeginCase& expected, Alter alter,
                          const DeviceState& state = gauge_state(),
                          const ObjectStatus* status = nullptr) {
    Gauge device(state);
    if (status != nullptr) {
        device.status.status = *status;
    }
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(164, 5);
    BeginObjectTransferRequest request;
    request.transaction_id = transaction(0x10);
    request.has_manifest = true;
    request.manifest = manifest_for(bytes);
    alter(request);
    const Answer answer =
        exchange(*device.dispatcher, type_of(MessageType::BEGIN_OBJECT_TRANSFER), 60,
                 encoded(request, encode_begin_object_transfer_request));
    OBDUCK_CHECK_EQ(std::string(expected.name) + ":" + std::to_string(answer.status) + "/" +
                        std::to_string(answer.detail),
                    std::string(expected.name) + ":" + std::to_string(code(expected.status)) +
                        "/" + std::to_string(code(expected.detail)));
    // Nothing reached staging.
    OBDUCK_CHECK_EQ(std::string(expected.name) + " opens=" + std::to_string(device.staging.opens),
                    std::string(expected.name) + " opens=0");
    OBDUCK_CHECK(!device.dispatcher->object_staging_active());
}

}  // namespace

OBDUCK_TEST(begin_refuses_each_condition_with_its_code_and_stages_nothing) {
    const auto none = [](BeginObjectTransferRequest&) {};

    {
        Gauge device;
        device.hello();
        const std::vector<uint8_t> garbage = {0x0a, 0x7f, 0x01};
        const Answer answer = exchange(
            *device.dispatcher, type_of(MessageType::BEGIN_OBJECT_TRANSFER), 61, garbage);
        OBDUCK_CHECK_EQ(answer.status, code(StatusCode::INVALID_ARGUMENT));
        OBDUCK_CHECK_EQ(answer.detail, code(DetailCode::MALFORMED_PAYLOAD));
    }

    const BeginCase identifier = {"identifier", StatusCode::INVALID_ARGUMENT,
                                  DetailCode::INVALID_IDENTIFIER};
    expect_begin_refused(identifier, [](BeginObjectTransferRequest& request) {
        uint8_t short_id[15] = {1};
        request.transaction_id.assign(short_id, sizeof(short_id));
    });
    expect_begin_refused(identifier,
                         [](BeginObjectTransferRequest& request) { request.has_manifest = false; });
    expect_begin_refused(identifier, [](BeginObjectTransferRequest& request) {
        request.manifest.sha256.assign(request.manifest.sha256.data(), 31);
        request.manifest.object_id = ObjectId();
        request.manifest.object_id.assign(request.manifest.sha256.data(), 31);
    });
    expect_begin_refused(identifier, [](BeginObjectTransferRequest& request) {
        uint8_t other[32] = {9};
        request.manifest.object_id.assign(other, sizeof(other));
    });
    expect_begin_refused(identifier, [](BeginObjectTransferRequest& request) {
        request.manifest.target_device_id.assign(request.manifest.target_device_id.data(), 15);
    });

    DeviceState factory = gauge_state();
    factory.project_id.clear();
    factory.device_id.clear();
    expect_begin_refused({"factory", StatusCode::WRONG_STATE, DetailCode::NOT_PROVISIONED}, none,
                         factory);
    DeviceState faulted = gauge_state();
    faulted.configuration_fault = true;
    expect_begin_refused({"faulted", StatusCode::WRONG_STATE, DetailCode::NOT_PROVISIONED}, none,
                         faulted);

    expect_begin_refused(
        {"firmware image", StatusCode::UNSUPPORTED, DetailCode::OBJECT_TYPE_UNSUPPORTED},
        [](BeginObjectTransferRequest& request) {
            request.manifest.object_type = OBJECT_TYPE_FIRMWARE_IMAGE;
        });
    expect_begin_refused(
        {"format 1", StatusCode::UNSUPPORTED, DetailCode::UNSUPPORTED_BUNDLE_FORMAT},
        [](BeginObjectTransferRequest& request) { request.manifest.format_version = 1; });
    expect_begin_refused({"another device", StatusCode::INVALID_ARGUMENT, DetailCode::WRONG_TARGET},
                         [](BeginObjectTransferRequest& request) {
                             uint8_t other[16] = {0xf0};
                             request.manifest.target_device_id.assign(other, sizeof(other));
                         });
    expect_begin_refused(
        {"another hardware", StatusCode::INVALID_ARGUMENT, DetailCode::WRONG_TARGET},
        [](BeginObjectTransferRequest& request) {
            request.manifest.target_hw.assign("waveshare-amoled-164");
        });
    expect_begin_refused(
        {"hardware prefix", StatusCode::INVALID_ARGUMENT, DetailCode::WRONG_TARGET},
        [](BeginObjectTransferRequest& request) {
            request.manifest.target_hw.assign("waveshare-amoled-14");
        });

    FakeStatus panel_down;
    panel_down.status.display_profile = DISPLAY_PROFILE_UNSPECIFIED;
    expect_begin_refused({"no panel", StatusCode::WRONG_STATE, DetailCode::DISPLAY_UNAVAILABLE},
                         none, gauge_state(), &panel_down.status);

    // D-090: a manifest declaring zero bytes is malformed, not too large.
    expect_begin_refused({"size 0", StatusCode::INVALID_ARGUMENT, DetailCode::MALFORMED_PAYLOAD},
                         [](BeginObjectTransferRequest& request) {
                             request.manifest.encoded_size = 0;
                             request.manifest.decoded_size_limit = 0;
                         });
    const BeginCase too_large = {"size", StatusCode::OUT_OF_SPACE, DetailCode::BUNDLE_TOO_LARGE};
    expect_begin_refused(too_large, [](BeginObjectTransferRequest& request) {
        request.manifest.encoded_size = MAX_DISPLAY_BUNDLE_BYTES + 1;
        request.manifest.decoded_size_limit = MAX_DISPLAY_BUNDLE_BYTES + 1;
    });
    expect_begin_refused(
        {"decoded limit", StatusCode::INVALID_ARGUMENT, DetailCode::DECLARED_SIZE_MISMATCH},
        [](BeginObjectTransferRequest& request) {
            request.manifest.decoded_size_limit = request.manifest.encoded_size + 1;
        });
}

OBDUCK_TEST(begin_checks_its_refusals_in_the_documented_order) {
    // Each request breaks two adjacent rules; the earlier one in docs/17's table answers.
    DeviceState factory = gauge_state();
    factory.project_id.clear();
    factory.device_id.clear();
    expect_begin_refused({"identifier before provisioning", StatusCode::INVALID_ARGUMENT,
                          DetailCode::INVALID_IDENTIFIER},
                         [](BeginObjectTransferRequest& request) {
                             request.manifest.target_device_id.assign(
                                 request.manifest.target_device_id.data(), 15);
                         },
                         factory);
    expect_begin_refused(
        {"provisioning before type", StatusCode::WRONG_STATE, DetailCode::NOT_PROVISIONED},
        [](BeginObjectTransferRequest& request) {
            request.manifest.object_type = OBJECT_TYPE_FIRMWARE_IMAGE;
        },
        factory);
    expect_begin_refused(
        {"type before format", StatusCode::UNSUPPORTED, DetailCode::OBJECT_TYPE_UNSUPPORTED},
        [](BeginObjectTransferRequest& request) {
            request.manifest.object_type = OBJECT_TYPE_FIRMWARE_IMAGE;
            request.manifest.format_version = 1;
        });
    expect_begin_refused(
        {"format before target", StatusCode::UNSUPPORTED, DetailCode::UNSUPPORTED_BUNDLE_FORMAT},
        [](BeginObjectTransferRequest& request) {
            request.manifest.format_version = 1;
            request.manifest.target_hw.assign("waveshare-amoled-164");
        });
    FakeStatus panel_down;
    panel_down.status.display_profile = DISPLAY_PROFILE_UNSPECIFIED;
    expect_begin_refused(
        {"target before panel", StatusCode::INVALID_ARGUMENT, DetailCode::WRONG_TARGET},
        [](BeginObjectTransferRequest& request) {
            request.manifest.target_hw.assign("waveshare-amoled-164");
        },
        gauge_state(), &panel_down.status);
    expect_begin_refused(
        {"panel before size", StatusCode::WRONG_STATE, DetailCode::DISPLAY_UNAVAILABLE},
        [](BeginObjectTransferRequest& request) {
            request.manifest.encoded_size = 0;
            request.manifest.decoded_size_limit = 0;
        },
        gauge_state(), &panel_down.status);
    expect_begin_refused(
        {"size before decoded limit", StatusCode::OUT_OF_SPACE, DetailCode::BUNDLE_TOO_LARGE},
        [](BeginObjectTransferRequest& request) {
            request.manifest.encoded_size = MAX_DISPLAY_BUNDLE_BYTES + 1;
        });
    expect_begin_refused(
        {"zero size before decoded limit", StatusCode::INVALID_ARGUMENT,
         DetailCode::MALFORMED_PAYLOAD},
        [](BeginObjectTransferRequest& request) { request.manifest.encoded_size = 0; });
}

OBDUCK_TEST(a_second_transaction_is_busy_and_the_same_one_resumes) {
    Gauge device;
    device.hello();
    const std::vector<uint8_t> first = object_bytes(1500, 1);
    const std::vector<uint8_t> second = object_bytes(800, 2);
    const TransactionId id = transaction(0x10);
    device.begin(id, manifest_for(first));
    device.chunk(id, 0, first, 1024);

    const Answer other = device.begin(transaction(0x20), manifest_for(second));
    OBDUCK_CHECK_EQ(other.status, code(StatusCode::BUSY));
    OBDUCK_CHECK_EQ(other.detail, code(DetailCode::TRANSACTION_BUSY));
    const Answer same_id = device.begin(id, manifest_for(second));
    OBDUCK_CHECK_EQ(same_id.status, code(StatusCode::BUSY));
    OBDUCK_CHECK_EQ(same_id.detail, code(DetailCode::TRANSACTION_BUSY));

    const Answer resume = device.begin(id, manifest_for(first));
    BeginObjectTransferResponse resumed;
    OBDUCK_CHECK(decode_begin_object_transfer_response(resume.payload.data(),
                                                       resume.payload.size(), resumed));
    OBDUCK_CHECK(resumed.resumed);
    OBDUCK_CHECK_EQ(resumed.next_offset, 1024u);
    OBDUCK_CHECK_EQ(device.staging.opens, 1);
}

// --- chunks -----------------------------------------------------------------------------------

OBDUCK_TEST(chunks_follow_provisionings_rules_at_the_advertised_size) {
    Gauge device(gauge_state(), true, true, 512);
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(2567, 11);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x10);

    // D-090: nothing staged is NOT_FOUND, as a commit answers it.
    const Answer none = device.chunk(id, 0, bytes, 512);
    OBDUCK_CHECK_EQ(none.status, code(StatusCode::NOT_FOUND));
    OBDUCK_CHECK_EQ(none.detail, code(DetailCode::NO_TRANSACTION));

    const Answer begin = device.begin(id, manifest);
    BeginObjectTransferResponse begun;
    OBDUCK_CHECK(decode_begin_object_transfer_response(begin.payload.data(), begin.payload.size(),
                                                       begun));
    OBDUCK_CHECK_EQ(begun.max_chunk_bytes, 512u);

    OBDUCK_CHECK_EQ(device.chunk(id, 0, bytes, 512).status, code(StatusCode::OK));

    const Answer duplicate = device.chunk(id, 0, bytes, 512);
    WriteObjectChunkResponse retried;
    OBDUCK_CHECK(decode_write_object_chunk_response(duplicate.payload.data(),
                                                    duplicate.payload.size(), retried));
    OBDUCK_CHECK(retried.duplicate_accepted);
    OBDUCK_CHECK_EQ(retried.next_offset, 512u);

    std::vector<uint8_t> altered = bytes;
    altered[100] = static_cast<uint8_t>(altered[100] ^ 0xff);
    const Answer conflict = device.chunk(id, 0, altered, 512);
    OBDUCK_CHECK_EQ(conflict.status, code(StatusCode::INTEGRITY_FAILED));
    OBDUCK_CHECK_EQ(conflict.detail, code(DetailCode::OVERLAP_CONFLICT));
    const Answer shorter = device.chunk(id, 0, bytes, 256);
    OBDUCK_CHECK_EQ(shorter.detail, code(DetailCode::OVERLAP_CONFLICT));

    const Answer gap = device.chunk(id, 1024, bytes, 512);
    OBDUCK_CHECK_EQ(gap.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(gap.detail, code(DetailCode::NON_CONTIGUOUS_CHUNK));

    // 513 bytes is within the codec's 1024 and over what this Gauge advertised.
    const Answer over = device.chunk(id, 512, bytes, 513);
    OBDUCK_CHECK_EQ(over.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(over.detail, code(DetailCode::MALFORMED_PAYLOAD));

    const Answer other = exchange(*device.dispatcher, type_of(MessageType::WRITE_OBJECT_CHUNK), 70,
                                  chunk_payload(transaction(0x20), 512, bytes.data() + 512, 512));
    OBDUCK_CHECK_EQ(other.status, code(StatusCode::NOT_FOUND));
    OBDUCK_CHECK_EQ(other.detail, code(DetailCode::TRANSACTION_MISMATCH));

    for (uint32_t offset = 512; offset < 2560; offset += 512) {
        OBDUCK_CHECK_EQ(device.chunk(id, offset, bytes, 512).status, code(StatusCode::OK));
    }
    std::vector<uint8_t> padded = bytes;
    padded.resize(2560 + 512, 0);
    const Answer past = device.chunk(id, 2560, padded, 512);
    OBDUCK_CHECK_EQ(past.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(past.detail, code(DetailCode::DECLARED_SIZE_MISMATCH));
    OBDUCK_CHECK_EQ(device.dispatcher->object_staged_next_offset(), 2560u);
    OBDUCK_CHECK_EQ(device.chunk(id, 2560, bytes, 7).status, code(StatusCode::OK));

    // Every refusal left staging as it was: the bytes commit and verify.
    const Answer commit = device.commit(id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(commit.status, code(StatusCode::OK));
    OBDUCK_CHECK(device.activator.staged == bytes);
}

OBDUCK_TEST(a_transaction_id_of_the_wrong_length_is_an_invalid_identifier_in_chunk_commit_and_abort) {
    // D-090: an identifier of the wrong length is INVALID_IDENTIFIER wherever it appears, in
    // provisioning's order: a chunk asks whether anything is staged first (C1 before C2), a
    // commit and an abort read the identifier first (K1 before K2).
    Gauge device;
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(1500, 41);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x10);
    TransactionId short_id;
    short_id.assign(id.data(), 15);

    const Answer chunk_unstaged =
        exchange(*device.dispatcher, type_of(MessageType::WRITE_OBJECT_CHUNK), 90,
                 chunk_payload(short_id, 0, bytes.data(), 100));
    OBDUCK_CHECK_EQ(chunk_unstaged.status, code(StatusCode::NOT_FOUND));
    OBDUCK_CHECK_EQ(chunk_unstaged.detail, code(DetailCode::NO_TRANSACTION));
    const Answer commit_unstaged = device.commit(short_id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(commit_unstaged.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(commit_unstaged.detail, code(DetailCode::INVALID_IDENTIFIER));
    const Answer abort_unstaged = device.abort(short_id);
    OBDUCK_CHECK_EQ(abort_unstaged.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(abort_unstaged.detail, code(DetailCode::INVALID_IDENTIFIER));

    device.begin(id, manifest);
    device.chunk(id, 0, bytes, 1024);
    const Answer chunk = exchange(*device.dispatcher, type_of(MessageType::WRITE_OBJECT_CHUNK), 91,
                                  chunk_payload(short_id, 1024, bytes.data() + 1024, 476));
    OBDUCK_CHECK_EQ(chunk.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(chunk.detail, code(DetailCode::INVALID_IDENTIFIER));
    device.chunk(id, 1024, bytes, 476);
    const Answer commit = device.commit(short_id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(commit.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(commit.detail, code(DetailCode::INVALID_IDENTIFIER));
    const Answer abort = device.abort(short_id);
    OBDUCK_CHECK_EQ(abort.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(abort.detail, code(DetailCode::INVALID_IDENTIFIER));

    // Each left staging as it was, and the same transfer commits.
    OBDUCK_CHECK(device.dispatcher->object_staging_active());
    OBDUCK_CHECK_EQ(device.dispatcher->object_staged_next_offset(), 1500u);
    OBDUCK_CHECK_EQ(device.activator.calls, 0);
    const Answer committed = device.commit(id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(committed.status, code(StatusCode::OK));
    OBDUCK_CHECK(committed.configuration_activated);
}

// --- CommitObjectTransfer and D-085 -----------------------------------------------------------

OBDUCK_TEST(a_commit_refused_before_the_bytes_are_examined_keeps_staging) {
    Gauge device;
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(2567, 13);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x10);
    device.begin(id, manifest);
    device.chunk(id, 0, bytes, 1024);

    const Answer early = device.commit(id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(early.status, code(StatusCode::WRONG_STATE));
    OBDUCK_CHECK_EQ(early.detail, code(DetailCode::INCOMPLETE_BUNDLE));
    // D-090: another size is wrong whatever was transferred, so it answers before the
    // transfer's completeness: INCOMPLETE_BUNDLE would send the Console to resume.
    const Answer early_size = device.commit(id, manifest.sha256, manifest.encoded_size - 1);
    OBDUCK_CHECK_EQ(early_size.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(early_size.detail, code(DetailCode::DECLARED_SIZE_MISMATCH));
    device.chunk(id, 1024, bytes, 1024);
    device.chunk(id, 2048, bytes, 519);

    const Answer size = device.commit(id, manifest.sha256, manifest.encoded_size - 1);
    OBDUCK_CHECK_EQ(size.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(size.detail, code(DetailCode::DECLARED_SIZE_MISMATCH));
    const Answer other = device.commit(transaction(0x20), manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(other.status, code(StatusCode::NOT_FOUND));
    OBDUCK_CHECK_EQ(other.detail, code(DetailCode::TRANSACTION_MISMATCH));
    const Answer digest =
        device.commit(id, digest_of(object_bytes(10, 1)), manifest.encoded_size);
    OBDUCK_CHECK_EQ(digest.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(digest.detail, code(DetailCode::DIGEST_MISMATCH));
    const Answer malformed = exchange(
        *device.dispatcher, type_of(MessageType::COMMIT_OBJECT_TRANSFER), 80, {0x0a, 0x7f});
    OBDUCK_CHECK_EQ(malformed.status, code(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(malformed.detail, code(DetailCode::MALFORMED_PAYLOAD));

    OBDUCK_CHECK_EQ(device.activator.calls, 0);
    OBDUCK_CHECK(device.dispatcher->object_staging_active());
    OBDUCK_CHECK_EQ(device.dispatcher->object_staged_next_offset(), 2567u);
    OBDUCK_CHECK(device.staging.has_record);

    // The same transfer still finishes.
    const Answer commit = device.commit(id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(commit.status, code(StatusCode::OK));
    OBDUCK_CHECK(commit.configuration_activated);
}

OBDUCK_TEST(staged_bytes_that_fail_their_digest_drop_staging_and_reach_no_activator) {
    Gauge device;
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(2567, 17);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x10);
    device.begin(id, manifest);
    device.stage(id, bytes, MAX_OBJECT_CHUNK_BYTES);
    device.staging.bytes[100] = static_cast<uint8_t>(device.staging.bytes[100] ^ 0xff);

    const Answer commit = device.commit(id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(commit.status, code(StatusCode::INTEGRITY_FAILED));
    OBDUCK_CHECK_EQ(commit.detail, code(DetailCode::DIGEST_MISMATCH));
    OBDUCK_CHECK_EQ(commit.human_detail, std::string("STAGED_BYTES_MISMATCH"));
    OBDUCK_CHECK(!commit.configuration_activated);
    OBDUCK_CHECK_EQ(device.activator.calls, 0);
    OBDUCK_CHECK(!device.dispatcher->object_staging_active());
    OBDUCK_CHECK(!device.staging.has_record);

    const Answer after = device.commit(id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(after.status, code(StatusCode::NOT_FOUND));
    OBDUCK_CHECK_EQ(after.detail, code(DetailCode::NO_TRANSACTION));
}

// D-085 and D-090: a staging read that fails while the commit hashes the staged bytes examined
// nothing. It is a storage fault, INTERNAL_ERROR / NONE, not STAGED_BYTES_MISMATCH, and the
// transfer stays staged, so the same commit succeeds once the read does.
OBDUCK_TEST(a_staging_read_fault_while_the_commit_hashes_is_an_internal_error_and_keeps_staging) {
    Gauge device;
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(2567, 29);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x30);
    device.begin(id, manifest);
    device.stage(id, bytes, MAX_OBJECT_CHUNK_BYTES);

    device.staging.fail_read = true;
    const Answer faulted = device.commit(id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(faulted.status, code(StatusCode::INTERNAL_ERROR));
    OBDUCK_CHECK_EQ(faulted.detail, code(DetailCode::NONE));
    OBDUCK_CHECK_EQ(faulted.human_detail, std::string("STAGING_READ_FAILED"));
    OBDUCK_CHECK(!faulted.configuration_activated);
    OBDUCK_CHECK_EQ(device.activator.calls, 0);
    OBDUCK_CHECK(device.dispatcher->object_staging_active());
    OBDUCK_CHECK_EQ(device.dispatcher->object_staged_next_offset(), 2567u);
    OBDUCK_CHECK(device.staging.has_record);
    OBDUCK_CHECK_EQ(device.staging.clears, 1);

    // GetObjectTransferStatus, which the Console reads after a refused commit (D-090), still
    // reports the transfer complete under its own ID.
    const Answer status = device.transfer_status();
    GetObjectTransferStatusResponse reported;
    OBDUCK_CHECK(decode_get_object_transfer_status_response(status.payload.data(),
                                                            status.payload.size(), reported));
    OBDUCK_CHECK(reported.transaction_active);
    OBDUCK_CHECK(reported.transaction_id.equals(id));
    OBDUCK_CHECK_EQ(reported.next_offset, 2567u);

    device.staging.fail_read = false;
    const Answer committed = device.commit(id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(committed.status, code(StatusCode::OK));
    OBDUCK_CHECK(committed.configuration_activated);
    OBDUCK_CHECK_EQ(device.activator.calls, 1);
    OBDUCK_CHECK(!device.dispatcher->object_staging_active());
}

OBDUCK_TEST(an_activator_refusal_reaches_the_console_drops_staging_and_restarts_nothing) {
    struct Refusal {
        StatusCode status;
        DetailCode detail;
        const char* reason;
    };
    const Refusal refusals[] = {
        {StatusCode::INVALID_ARGUMENT, DetailCode::BUNDLE_CONTENT_INVALID,
         "STYLE_KIND_MISMATCH view 1 widget 1"},
        {StatusCode::WRONG_STATE, DetailCode::DICTIONARY_MISMATCH, "DICTIONARY_MISMATCH"},
        {StatusCode::INVALID_ARGUMENT, DetailCode::WRONG_TARGET, "DISPLAY_PROFILE_MISMATCH"},
        {StatusCode::INVALID_ARGUMENT, DetailCode::MALFORMED_PAYLOAD, "DECODE_FAILED"},
        {StatusCode::INTERNAL_ERROR, DetailCode::CONFIGURATION_STORE_FAILED, "SLOT_WRITE_FAILED"},
    };
    for (const Refusal& refusal : refusals) {
        Gauge device;
        device.hello();
        const std::vector<uint8_t> bytes = object_bytes(329, 19);
        const ObjectManifest manifest = manifest_for(bytes);
        const TransactionId id = transaction(0x20);
        device.activator.result =
            FakeActivator::refused(refusal.status, refusal.detail, refusal.reason);
        device.begin(id, manifest);
        device.stage(id, bytes, MAX_OBJECT_CHUNK_BYTES);

        const Answer commit = device.commit(id, manifest.sha256, manifest.encoded_size);
        OBDUCK_CHECK_EQ(commit.status, code(refusal.status));
        OBDUCK_CHECK_EQ(commit.detail, code(refusal.detail));
        OBDUCK_CHECK_EQ(commit.human_detail, std::string(refusal.reason));
        OBDUCK_CHECK(!commit.configuration_activated);
        OBDUCK_CHECK_EQ(device.activator.calls, 1);
        OBDUCK_CHECK(!device.activator.active_present);
        OBDUCK_CHECK(!device.dispatcher->object_staging_active());
        OBDUCK_CHECK(!device.staging.has_record);
    }
}

OBDUCK_TEST(a_commit_with_no_digest_refuses_and_keeps_the_transfer) {
    ScriptedObjectStaging staging;
    FakeActivator activator;
    FakeStatus status;
    DispatcherConfig config;
    config.device = gauge_state();
    config.objects.staging = &staging;
    config.objects.activator = &activator;
    config.objects.status = &status;
    Dispatcher dispatcher(config);
    exchange(dispatcher, type_of(MessageType::HELLO), 1, hello_payload());
    const std::vector<uint8_t> bytes = object_bytes(100, 23);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x10);
    exchange(dispatcher, type_of(MessageType::BEGIN_OBJECT_TRANSFER), 2,
             begin_payload(id, manifest));
    exchange(dispatcher, type_of(MessageType::WRITE_OBJECT_CHUNK), 3,
             chunk_payload(id, 0, bytes.data(), bytes.size()));
    const Answer commit = exchange(dispatcher, type_of(MessageType::COMMIT_OBJECT_TRANSFER), 4,
                                   commit_payload(id, manifest.sha256, manifest.encoded_size));
    OBDUCK_CHECK_EQ(commit.status, code(StatusCode::INTERNAL_ERROR));
    OBDUCK_CHECK_EQ(activator.calls, 0);
    OBDUCK_CHECK(dispatcher.object_staging_active());
}

// --- abort, status, persistence ---------------------------------------------------------------

OBDUCK_TEST(abort_erases_only_the_named_transaction_and_is_always_ok) {
    Gauge device;
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(164, 29);
    const TransactionId id = transaction(0x10);
    device.begin(id, manifest_for(bytes));
    device.stage(id, bytes, MAX_OBJECT_CHUNK_BYTES);

    const Answer other = device.abort(transaction(0x20));
    AbortObjectTransferResponse kept;
    OBDUCK_CHECK(decode_abort_object_transfer_response(other.payload.data(), other.payload.size(),
                                                       kept));
    OBDUCK_CHECK_EQ(other.status, code(StatusCode::OK));
    OBDUCK_CHECK(!kept.staging_cleared);
    OBDUCK_CHECK(device.dispatcher->object_staging_active());

    const Answer named = device.abort(id);
    AbortObjectTransferResponse cleared;
    OBDUCK_CHECK(decode_abort_object_transfer_response(named.payload.data(), named.payload.size(),
                                                       cleared));
    OBDUCK_CHECK(cleared.staging_cleared);
    OBDUCK_CHECK(!device.dispatcher->object_staging_active());
    OBDUCK_CHECK(!device.staging.has_record);

    const Answer again = device.abort(id);
    AbortObjectTransferResponse repeated;
    OBDUCK_CHECK(decode_abort_object_transfer_response(again.payload.data(), again.payload.size(),
                                                       repeated));
    OBDUCK_CHECK_EQ(again.status, code(StatusCode::OK));
    OBDUCK_CHECK(!repeated.staging_cleared);

    const Answer status = device.transfer_status();
    GetObjectTransferStatusResponse clean;
    OBDUCK_CHECK(decode_get_object_transfer_status_response(status.payload.data(),
                                                            status.payload.size(), clean));
    OBDUCK_CHECK(!clean.transaction_active);
    OBDUCK_CHECK(clean.transaction_id.empty());
}

OBDUCK_TEST(get_object_status_reports_the_source_and_the_pending_transaction) {
    Gauge device;
    device.status.status.active.present = true;
    device.status.status.active.sha256 = digest_of(object_bytes(164, 1));
    device.status.status.active.encoded_size = 164;
    device.status.status.active.format_version = SUPPORTED_DISPLAY_BUNDLE_FORMAT;
    device.status.status.boot_outcome = OBJECT_BOOT_OUTCOME_FELL_BACK;
    device.status.status.boot_detail.assign("DEVICE_MISMATCH");
    device.status.status.dictionary_current = true;
    device.status.status.built_in_layout = false;
    // D-100: the style, font and unit values the image draws, carried through as given.
    DisplaySupport& support = device.status.status.display_support;
    support.present = true;
    support.gauge_styles[0] = 1;
    support.gauge_styles[1] = 7;
    support.gauge_style_count = 2;
    support.value_fonts[0] = 19;
    support.value_font_count = 1;
    for (uint32_t unit = 0; unit < MAX_SUPPORTED_DISPLAY_UNITS; unit++) {
        support.display_units[unit] = unit;
    }
    support.display_unit_count = MAX_SUPPORTED_DISPLAY_UNITS;
    device.hello();

    const std::vector<uint8_t> bytes = object_bytes(300, 2);
    const TransactionId id = transaction(0x30);
    device.begin(id, manifest_for(bytes));

    const Answer answer = device.object_status();
    OBDUCK_CHECK_EQ(answer.status, code(StatusCode::OK));
    GetObjectStatusResponse status;
    OBDUCK_CHECK(decode_get_object_status_response(answer.payload.data(), answer.payload.size(),
                                                   status));
    OBDUCK_CHECK_EQ(status.object_type, OBJECT_TYPE_DISPLAY_BUNDLE);
    OBDUCK_CHECK_EQ(status.supported_format_count, static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(status.supported_formats[0], SUPPORTED_DISPLAY_BUNDLE_FORMAT);
    OBDUCK_CHECK_EQ(status.max_encoded_bytes, MAX_DISPLAY_BUNDLE_BYTES);
    OBDUCK_CHECK(status.active.present);
    OBDUCK_CHECK(status.active.sha256.equals(device.status.status.active.sha256));
    OBDUCK_CHECK(!status.previous.present);
    OBDUCK_CHECK_EQ(status.boot_outcome, OBJECT_BOOT_OUTCOME_FELL_BACK);
    OBDUCK_CHECK(status.boot_detail.equals("DEVICE_MISMATCH"));
    OBDUCK_CHECK(status.has_display);
    OBDUCK_CHECK_EQ(status.display_profile, DISPLAY_PROFILE_WAVESHARE_143_CO5300);
    OBDUCK_CHECK(status.dictionary_current);
    OBDUCK_CHECK(!status.built_in_layout);
    OBDUCK_CHECK(status.display_support.present);
    OBDUCK_CHECK_EQ(status.display_support.gauge_style_count, static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(status.display_support.gauge_styles[1], 7u);
    OBDUCK_CHECK_EQ(status.display_support.value_font_count, static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(status.display_support.value_fonts[0], 19u);
    OBDUCK_CHECK_EQ(status.display_support.display_unit_count, MAX_SUPPORTED_DISPLAY_UNITS);
    OBDUCK_CHECK_EQ(status.display_support.display_units[31], 31u);
    OBDUCK_CHECK(status.pending_transaction_id.equals(id));

    const Answer unsupported = device.object_status(OBJECT_TYPE_FIRMWARE_IMAGE);
    OBDUCK_CHECK_EQ(unsupported.status, code(StatusCode::UNSUPPORTED));
    OBDUCK_CHECK_EQ(unsupported.detail, code(DetailCode::OBJECT_TYPE_UNSUPPORTED));
}

OBDUCK_TEST(an_object_transaction_survives_a_reboot_and_resumes_where_it_stopped) {
    Gauge device;
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(2567, 31);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x10);
    device.begin(id, manifest);
    device.chunk(id, 0, bytes, 1024);
    device.chunk(id, 1024, bytes, 1024);

    device.reboot();
    OBDUCK_CHECK(device.dispatcher->object_staging_active());
    OBDUCK_CHECK_EQ(device.dispatcher->object_staged_next_offset(), 2048u);
    device.hello();
    const Answer resume = device.begin(id, manifest);
    BeginObjectTransferResponse resumed;
    OBDUCK_CHECK(decode_begin_object_transfer_response(resume.payload.data(),
                                                       resume.payload.size(), resumed));
    OBDUCK_CHECK(resumed.resumed);
    OBDUCK_CHECK_EQ(resumed.next_offset, 2048u);
    // The duplicate window did not survive the reboot.
    OBDUCK_CHECK_EQ(device.chunk(id, 1024, bytes, 1024).detail,
                    code(DetailCode::NON_CONTIGUOUS_CHUNK));
    OBDUCK_CHECK_EQ(device.chunk(id, 2048, bytes, 519).status, code(StatusCode::OK));
    OBDUCK_CHECK_EQ(device.commit(id, manifest.sha256, manifest.encoded_size).status,
                    code(StatusCode::OK));
    OBDUCK_CHECK(device.activator.staged == bytes);
}

OBDUCK_TEST(object_and_provisioning_staging_never_evict_each_other) {
    Gauge device;
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(500, 37);
    const TransactionId object_id = transaction(0x10);
    device.begin(object_id, manifest_for(bytes));
    device.chunk(object_id, 0, bytes, 500);

    // A provisioning transaction begins beside it.
    BeginProvisionRequest provision;
    provision.transaction_id = transaction(0x50);
    provision.has_manifest = true;
    provision.manifest.bundle_format_version = SUPPORTED_BUNDLE_FORMAT_VERSION;
    provision.manifest.target_device_id = gauge_id();
    provision.manifest.target_hardware.assign(HARDWARE);
    provision.manifest.project_id = gauge_state().project_id;
    provision.manifest.project_revision = 4;
    provision.manifest.encoded_size = 100;
    provision.manifest.decoded_size_limit = 100;
    provision.manifest.sha256 = digest_of(object_bytes(100, 1));
    uint8_t buffer[MAX_PROVISION_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    OBDUCK_CHECK(encode_begin_provision_request(provision, buffer, sizeof(buffer), length));
    const Answer begun = exchange(*device.dispatcher, type_of(MessageType::BEGIN_PROVISION), 90,
                                  std::vector<uint8_t>(buffer, buffer + length));
    OBDUCK_CHECK_EQ(begun.status, code(StatusCode::OK));
    OBDUCK_CHECK(device.dispatcher->staging_active());
    OBDUCK_CHECK(device.dispatcher->object_staging_active());

    // Aborting one leaves the other.
    AbortProvisionRequest abort;
    abort.transaction_id = provision.transaction_id;
    OBDUCK_CHECK(encode_abort_provision_request(abort, buffer, sizeof(buffer), length));
    exchange(*device.dispatcher, type_of(MessageType::ABORT_PROVISION), 91,
             std::vector<uint8_t>(buffer, buffer + length));
    OBDUCK_CHECK(!device.dispatcher->staging_active());
    OBDUCK_CHECK(device.dispatcher->object_staging_active());
    OBDUCK_CHECK_EQ(device.dispatcher->object_staged_next_offset(), 500u);
}

OBDUCK_TEST(an_object_staging_failure_at_each_step_is_named_and_nothing_is_reported_open) {
    const std::vector<uint8_t> bytes = object_bytes(1500, 41);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x10);
    {
        Gauge device;
        device.hello();
        device.staging.fail_open = true;
        const Answer begin = device.begin(id, manifest);
        OBDUCK_CHECK_EQ(begin.status, code(StatusCode::INTERNAL_ERROR));
        OBDUCK_CHECK_EQ(begin.human_detail, std::string("STAGING_OPEN_FAILED"));
        OBDUCK_CHECK(!device.dispatcher->object_staging_active());
    }
    {
        Gauge device;
        device.hello();
        device.begin(id, manifest);
        device.staging.fail_write = true;
        const Answer write = device.chunk(id, 0, bytes, 1024);
        OBDUCK_CHECK_EQ(write.human_detail, std::string("STAGING_WRITE_FAILED"));
        OBDUCK_CHECK_EQ(device.dispatcher->object_staged_next_offset(), 0u);
        device.staging.fail_write = false;
        device.staging.fail_progress = true;
        const Answer progress = device.chunk(id, 0, bytes, 1024);
        OBDUCK_CHECK_EQ(progress.human_detail, std::string("STAGING_PROGRESS_FAILED"));
        OBDUCK_CHECK_EQ(device.dispatcher->object_staged_next_offset(), 0u);
    }
    {
        Gauge device;
        device.hello();
        device.begin(id, manifest);
        device.staging.fail_clear = true;
        const Answer abort = device.abort(id);
        OBDUCK_CHECK_EQ(abort.status, code(StatusCode::INTERNAL_ERROR));
        OBDUCK_CHECK_EQ(abort.human_detail, std::string("STAGING_CLEAR_FAILED"));
        OBDUCK_CHECK(!device.dispatcher->object_staging_active());
        OBDUCK_CHECK(device.dispatcher->device().storage_fault);
    }
}

OBDUCK_TEST(an_object_request_retried_with_its_payload_is_replayed_and_another_payload_conflicts) {
    Gauge device;
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(1500, 43);
    const TransactionId id = transaction(0x10);
    const std::vector<uint8_t> begin = begin_payload(id, manifest_for(bytes));
    const Answer first =
        exchange(*device.dispatcher, type_of(MessageType::BEGIN_OBJECT_TRANSFER), 600, begin);
    const Answer replay =
        exchange(*device.dispatcher, type_of(MessageType::BEGIN_OBJECT_TRANSFER), 600, begin);
    OBDUCK_CHECK(replay.payload == first.payload);
    OBDUCK_CHECK_EQ(device.staging.opens, 1);
    const Answer conflict =
        exchange(*device.dispatcher, type_of(MessageType::WRITE_OBJECT_CHUNK), 600,
                 chunk_payload(id, 0, bytes.data(), 1024));
    OBDUCK_CHECK_EQ(conflict.status, code(StatusCode::REQUEST_ID_CONFLICT));
    OBDUCK_CHECK_EQ(device.staging.writes, 0);
}

// --- IdentifyGauge ----------------------------------------------------------------------------

OBDUCK_TEST(identify_clamps_to_thirty_seconds_ends_on_zero_and_needs_a_running_panel) {
    Gauge device;
    const Answer five = device.identify_for(5000);
    IdentifyGaugeResponse shown;
    OBDUCK_CHECK(decode_identify_gauge_response(five.payload.data(), five.payload.size(), shown));
    OBDUCK_CHECK_EQ(five.status, code(StatusCode::OK));
    OBDUCK_CHECK_EQ(shown.duration_ms, 5000u);
    OBDUCK_CHECK_EQ(device.identify.last_duration_ms, 5000u);

    const Answer long_one = device.identify_for(60000);
    OBDUCK_CHECK(decode_identify_gauge_response(long_one.payload.data(), long_one.payload.size(),
                                                shown));
    OBDUCK_CHECK_EQ(shown.duration_ms, MAX_IDENTIFY_DURATION_MS);
    OBDUCK_CHECK_EQ(device.identify.last_duration_ms, MAX_IDENTIFY_DURATION_MS);

    const Answer end = device.identify_for(0);
    OBDUCK_CHECK_EQ(end.status, code(StatusCode::OK));
    OBDUCK_CHECK_EQ(device.identify.last_duration_ms, 0u);

    device.identify.panel_running = false;
    const Answer dark = device.identify_for(1000);
    OBDUCK_CHECK_EQ(dark.status, code(StatusCode::WRONG_STATE));
    OBDUCK_CHECK_EQ(dark.detail, code(DetailCode::DISPLAY_UNAVAILABLE));

    // A factory Gauge identifies too: it is how an operator finds which unit is which.
    DeviceState factory = gauge_state();
    factory.project_id.clear();
    factory.device_id.clear();
    Gauge fresh(factory);
    OBDUCK_CHECK_EQ(fresh.identify_for(1000).status, code(StatusCode::OK));
}

// --- the memory staging slot ------------------------------------------------------------------

OBDUCK_TEST(an_object_installs_over_the_memory_slot_and_a_reboot_forgets_the_transfer) {
    MemoryObjectStagingStore<OBJECT_CAPACITY> staging;
    FakeActivator activator;
    FakeStatus status;
    TestDigest digest;
    DispatcherConfig config;
    config.device = gauge_state();
    config.digest = &digest;
    config.objects.staging = &staging;
    config.objects.activator = &activator;
    config.objects.status = &status;
    std::unique_ptr<Dispatcher> dispatcher(new Dispatcher(config));
    exchange(*dispatcher, type_of(MessageType::HELLO), 1, hello_payload());

    const std::vector<uint8_t> bytes = object_bytes(1500, 47);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x10);
    OBDUCK_CHECK_EQ(exchange(*dispatcher, type_of(MessageType::BEGIN_OBJECT_TRANSFER), 2,
                             begin_payload(id, manifest))
                        .status,
                    code(StatusCode::OK));
    exchange(*dispatcher, type_of(MessageType::WRITE_OBJECT_CHUNK), 3,
             chunk_payload(id, 0, bytes.data(), 1024));

    // Memory does not survive a restart, so neither does the transfer.
    dispatcher.reset(new Dispatcher(config));
    OBDUCK_CHECK(!dispatcher->object_staging_active());
    exchange(*dispatcher, type_of(MessageType::HELLO), 1, hello_payload());
    exchange(*dispatcher, type_of(MessageType::BEGIN_OBJECT_TRANSFER), 4,
             begin_payload(id, manifest));
    exchange(*dispatcher, type_of(MessageType::WRITE_OBJECT_CHUNK), 5,
             chunk_payload(id, 0, bytes.data(), 1024));
    exchange(*dispatcher, type_of(MessageType::WRITE_OBJECT_CHUNK), 6,
             chunk_payload(id, 1024, bytes.data() + 1024, 476));
    const Answer commit = exchange(*dispatcher, type_of(MessageType::COMMIT_OBJECT_TRANSFER), 7,
                                   commit_payload(id, manifest.sha256, manifest.encoded_size));
    OBDUCK_CHECK_EQ(commit.status, code(StatusCode::OK));
    OBDUCK_CHECK(commit.configuration_activated);
    OBDUCK_CHECK(activator.staged == bytes);

    // The slot refuses what it cannot hold.
    uint8_t byte = 0;
    OBDUCK_CHECK(!staging.write(OBJECT_CAPACITY, &byte, 1));
    OBDUCK_CHECK(!staging.read(OBJECT_CAPACITY - 1, &byte, 2));
    OBDUCK_CHECK(!staging.record_progress(OBJECT_CAPACITY + 1));
}

OBDUCK_TEST(an_activator_refusal_on_the_devices_state_keeps_staging_and_the_transfer_commits_later) {
    // display_bundle refuses a commit with no panel running before it decodes the bytes. D-085:
    // a refusal made before the staged bytes are examined keeps them. So do the other two codes
    // about the device's state rather than the object.
    const DetailCode codes[] = {DetailCode::DISPLAY_UNAVAILABLE, DetailCode::NOT_PROVISIONED,
                                DetailCode::OBJECT_TYPE_UNSUPPORTED};
    for (const DetailCode detail : codes) {
        Gauge device;
        device.hello();
        const std::vector<uint8_t> bytes = object_bytes(1500, 53);
        const ObjectManifest manifest = manifest_for(bytes);
        const TransactionId id = transaction(0x10);
        device.begin(id, manifest);
        device.stage(id, bytes, MAX_OBJECT_CHUNK_BYTES);

        device.activator.result = FakeActivator::refused(
            detail == DetailCode::OBJECT_TYPE_UNSUPPORTED ? StatusCode::UNSUPPORTED
                                                          : StatusCode::WRONG_STATE,
            detail, "", false);
        const Answer refused = device.commit(id, manifest.sha256, manifest.encoded_size);
        OBDUCK_CHECK_EQ(refused.detail, code(detail));
        OBDUCK_CHECK(!refused.configuration_activated);
        OBDUCK_CHECK(device.dispatcher->object_staging_active());
        OBDUCK_CHECK_EQ(device.dispatcher->object_staged_next_offset(), 1500u);
        OBDUCK_CHECK(device.staging.has_record);

        // The panel comes up; the same transfer commits without being sent again.
        device.activator.result = FakeActivator::accepted();
        const Answer commit = device.commit(id, manifest.sha256, manifest.encoded_size);
        OBDUCK_CHECK_EQ(commit.status, code(StatusCode::OK));
        OBDUCK_CHECK(commit.configuration_activated);
        OBDUCK_CHECK(device.activator.staged == bytes);
        OBDUCK_CHECK(!device.dispatcher->object_staging_active());
    }
}

OBDUCK_TEST(an_activator_refusal_that_does_not_say_whether_it_looked_drops_staging) {
    // ObjectActivationResult's bytes_examined is true unless the activator sets it: a refusal
    // that forgets to say drops staging rather than keeping bytes no retry can make acceptable.
    // The code is a device-state one, the kind an activator refusing before it looked would use.
    Gauge device;
    device.hello();
    const std::vector<uint8_t> bytes = object_bytes(700, 62);
    const ObjectManifest manifest = manifest_for(bytes);
    const TransactionId id = transaction(0x10);
    device.begin(id, manifest);
    device.stage(id, bytes, MAX_OBJECT_CHUNK_BYTES);
    ObjectActivationResult silent;
    silent.status = StatusCode::WRONG_STATE;
    silent.detail_code = static_cast<uint32_t>(DetailCode::DISPLAY_UNAVAILABLE);
    silent.reason = "PANEL_NOT_RUNNING";
    device.activator.result = silent;

    const Answer refused = device.commit(id, manifest.sha256, manifest.encoded_size);
    OBDUCK_CHECK_EQ(refused.status, code(StatusCode::WRONG_STATE));
    OBDUCK_CHECK_EQ(refused.detail, code(DetailCode::DISPLAY_UNAVAILABLE));
    OBDUCK_CHECK_EQ(device.activator.calls, 1);
    OBDUCK_CHECK(!device.dispatcher->object_staging_active());
    OBDUCK_CHECK(!device.staging.has_record);
}

OBDUCK_TEST(staging_follows_the_activators_bytes_examined_flag_never_its_detail_code) {
    // D-085 by what the activator says it did, not by which code it chose. A device-state code
    // after the bytes were judged drops staging; any code before they were looked at keeps it.
    struct Case {
        const char* name;
        StatusCode status;
        DetailCode detail;
        bool bytes_examined;
        bool kept;
    };
    const Case cases[] = {
        {"a state code after judging", StatusCode::WRONG_STATE, DetailCode::NOT_PROVISIONED, true,
         false},
        {"a panel code after judging", StatusCode::WRONG_STATE, DetailCode::DISPLAY_UNAVAILABLE,
         true, false},
        {"another code before looking", StatusCode::INTERNAL_ERROR, DetailCode::NONE, false, true},
        {"a content code before looking", StatusCode::INVALID_ARGUMENT,
         DetailCode::BUNDLE_CONTENT_INVALID, false, true},
    };
    for (const Case& item : cases) {
        Gauge device;
        device.hello();
        const std::vector<uint8_t> bytes = object_bytes(700, 61);
        const ObjectManifest manifest = manifest_for(bytes);
        const TransactionId id = transaction(0x10);
        device.begin(id, manifest);
        device.stage(id, bytes, MAX_OBJECT_CHUNK_BYTES);
        device.activator.result =
            FakeActivator::refused(item.status, item.detail, item.name, item.bytes_examined);

        const Answer refused = device.commit(id, manifest.sha256, manifest.encoded_size);
        OBDUCK_CHECK_EQ(refused.detail, code(item.detail));
        OBDUCK_CHECK_EQ(std::string(item.name) + (device.dispatcher->object_staging_active()
                                                      ? " kept"
                                                      : " dropped"),
                        std::string(item.name) + (item.kept ? " kept" : " dropped"));
        OBDUCK_CHECK_EQ(device.staging.has_record, item.kept);
    }
}
