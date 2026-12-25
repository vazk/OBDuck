// The product protocol over a byte stream: record reassembly, whole replies, connection
// edges, and docs/17 transaction step 6.

#include "obduck/usb_transport/product_session.hpp"

#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"

#include "obduck_test.hpp"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace obduck::usb_protocol;
using obduck::usb_transport::ByteOutput;
using obduck::usb_transport::ProductSession;

namespace {

constexpr std::size_t STAGING_BYTES = 4096;

class ByteDigest : public Digest {
public:
    void reset() override {
        sum_ = 0;
    }
    void update(const uint8_t* data, std::size_t length) override {
        for (std::size_t index = 0; index < length; index = index + 1) {
            sum_ = static_cast<uint8_t>(sum_ + data[index]);
        }
    }
    void finish(uint8_t* out_32) override {
        std::memset(out_32, sum_, 32);
    }

private:
    uint8_t sum_ = 0;
};

class AcceptingActivator : public ConfigurationActivator {
public:
    ActivationResult activate(const StagingStore& staging, std::size_t length,
                              const BundleManifest& manifest) override {
        (void)staging;
        (void)length;
        (void)manifest;
        ActivationResult result;
        result.activated = activate_ok;
        if (!activate_ok) {
            result.status = StatusCode::INTERNAL_ERROR;
            result.reason = "REFUSED_FOR_THE_TEST";
        }
        return result;
    }

    bool activate_ok = true;
};

class RecordingOutput : public ByteOutput {
public:
    bool queue(const uint8_t* bytes, std::size_t length) override {
        if (session != nullptr) {
            // Transaction step 6: whatever the session is doing, it must not have decided
            // to restart before this record is safely in the queue.
            restart_due_before_queue = restart_due_before_queue || session->restart_due();
        }
        if (refuse_next > 0) {
            refuse_next = refuse_next - 1;
            refused = refused + 1;
            return false;
        }
        written.insert(written.end(), bytes, bytes + length);
        queued_calls = queued_calls + 1;
        return true;
    }

    void flush() override {
        flushes = flushes + 1;
    }

    std::vector<uint8_t> written;
    ProductSession* session = nullptr;
    int refuse_next = 0;
    int refused = 0;
    int queued_calls = 0;
    int flushes = 0;
    bool restart_due_before_queue = false;
};

struct Rig {
    MemoryStagingStore<STAGING_BYTES> staging;
    ByteDigest digest;
    AcceptingActivator activator;
    std::unique_ptr<Dispatcher> dispatcher;
    RecordingOutput output;
    std::unique_ptr<ProductSession> session;

    Rig() {
        DispatcherConfig config;
        config.origin = TransportOrigin::LOCAL_USB;
        config.device.kind = DEVICE_ROLE_GAUGE;
        config.device.hardware_revision.assign("rig");
        config.device.firmware_version.assign("t");
        const uint8_t mac[6] = {0x02, 1, 2, 3, 4, 5};
        config.device.factory_wifi_mac.assign(mac, 6);
        config.staging = &staging;
        config.digest = &digest;
        config.activator = &activator;
        dispatcher.reset(new Dispatcher(config));
        session.reset(new ProductSession(*dispatcher, output));
        output.session = session.get();
    }
};

std::vector<uint8_t> record_for(MessageType type, uint32_t request_id,
                                const std::vector<uint8_t>& payload) {
    UsbHeader header;
    header.message_type = static_cast<uint16_t>(type);
    header.flags = FLAG_REQUEST;
    header.request_id = request_id;
    header.payload_length = static_cast<uint32_t>(payload.size());
    std::vector<uint8_t> wire(MAX_WIRE_RECORD_SIZE, 0);
    wire.resize(encode_record(header, payload.empty() ? nullptr : payload.data(), payload.size(),
                              wire.data(), wire.size()));
    return wire;
}

std::vector<uint8_t> hello_payload() {
    HelloRequest hello;
    hello.console_protocol_major = PROTOCOL_MAJOR;
    hello.console_version.assign("t");
    std::vector<uint8_t> out(MAX_HELLO_REQUEST_ENCODED, 0);
    std::size_t length = 0;
    encode_hello_request(hello, out.data(), out.size(), length);
    out.resize(length);
    return out;
}

// The records in `stream`, in order, as (type, request id, status).
struct Answer {
    uint16_t type;
    uint32_t request_id;
    uint32_t status;
    std::vector<uint8_t> payload;
};

std::vector<Answer> parse(const std::vector<uint8_t>& stream) {
    std::vector<Answer> answers;
    auto receiver = std::make_unique<RecordReceiver>();
    for (const uint8_t byte : stream) {
        const ReceiveOutcome outcome = receiver->push(byte);
        if (outcome.status == ReceiveStatus::RECORD) {
            Answer answer;
            answer.type = outcome.validation.header.message_type;
            answer.request_id = outcome.validation.header.request_id;
            answer.payload.assign(outcome.validation.payload,
                                  outcome.validation.payload + outcome.validation.payload_length);
            ResponseStatus preamble;
            answer.status = decode_response_preamble(answer.payload.data(), answer.payload.size(),
                                                     preamble)
                                ? preamble.status
                                : 0xFFFFFFFFu;
            answers.push_back(answer);
        }
    }
    return answers;
}

// The last answer, or a marker the checks below can tell from any real one.
Answer last_answer(const std::vector<Answer>& answers) {
    if (answers.empty()) {
        Answer none;
        none.type = 0xFFFFu;
        none.request_id = 0;
        none.status = 0xFFFFFFFFu;
        return none;
    }
    return answers.back();
}

TransactionId tx_id(uint8_t seed) {
    TransactionId id;
    uint8_t bytes[16];
    std::memset(bytes, seed, 16);
    id.assign(bytes, 16);
    return id;
}

// Everything needed to reach CommitProvision.
struct Provision {
    std::vector<uint8_t> bundle = std::vector<uint8_t>(32, 0x07);
    BundleManifest manifest;
    TransactionId id = tx_id(0x33);

    Provision() {
        manifest.bundle_format_version = SUPPORTED_BUNDLE_FORMAT_VERSION;
        const uint8_t target[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        manifest.target_device_id.assign(target, 16);
        manifest.target_hardware.assign("rig");
        const uint8_t project[16] = {7, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        manifest.project_id.assign(project, 16);
        manifest.project_revision = 1;
        manifest.encoded_size = bundle.size();
        manifest.decoded_size_limit = bundle.size();
        uint8_t sum = 0;
        for (uint8_t byte : bundle) {
            sum = static_cast<uint8_t>(sum + byte);
        }
        uint8_t hash[32];
        std::memset(hash, sum, 32);
        manifest.sha256.assign(hash, 32);
    }

    std::vector<uint8_t> begin() const {
        BeginProvisionRequest request;
        request.transaction_id = id;
        request.has_manifest = true;
        request.manifest = manifest;
        std::vector<uint8_t> out(MAX_PROVISION_REQUEST_ENCODED, 0);
        std::size_t length = 0;
        encode_begin_provision_request(request, out.data(), out.size(), length);
        out.resize(length);
        return out;
    }

    std::vector<uint8_t> chunk() const {
        WriteProvisionChunkRequest request;
        request.transaction_id = id;
        request.offset = 0;
        request.data.assign(bundle.data(), bundle.size());
        std::vector<uint8_t> out(MAX_PROVISION_REQUEST_ENCODED, 0);
        std::size_t length = 0;
        encode_write_provision_chunk_request(request, out.data(), out.size(), length);
        out.resize(length);
        return out;
    }

    std::vector<uint8_t> commit() const {
        CommitProvisionRequest request;
        request.transaction_id = id;
        request.sha256 = manifest.sha256;
        request.encoded_size = manifest.encoded_size;
        std::vector<uint8_t> out(MAX_PROVISION_REQUEST_ENCODED, 0);
        std::size_t length = 0;
        encode_commit_provision_request(request, out.data(), out.size(), length);
        out.resize(length);
        return out;
    }
};

// Feeds whole records and counts the replies that came back for them.
void send(ProductSession& session, const std::vector<uint8_t>& record) {
    session.receive(record.data(), record.size());
}

void send_to_commit(Rig& rig, const Provision& provision) {
    send(*rig.session, record_for(MessageType::HELLO, 1, hello_payload()));
    send(*rig.session, record_for(MessageType::BEGIN_PROVISION, 2, provision.begin()));
    send(*rig.session, record_for(MessageType::WRITE_PROVISION_CHUNK, 3, provision.chunk()));
}

}  // namespace

OBDUCK_TEST(a_hello_answered_across_every_possible_split_of_its_bytes) {
    const std::vector<uint8_t> record = record_for(MessageType::HELLO, 7, hello_payload());
    for (std::size_t split = 0; split <= record.size(); split = split + 1) {
        Rig rig;
        rig.session->receive(record.data(), split);
        rig.session->receive(record.data() + split, record.size() - split);
        const std::vector<Answer> answers = parse(rig.output.written);
        OBDUCK_CHECK_EQ(answers.size(), std::size_t{1});
        if (answers.size() == 1) {
            OBDUCK_CHECK_EQ(answers[0].type, static_cast<uint16_t>(MessageType::HELLO));
            OBDUCK_CHECK_EQ(answers[0].request_id, 7u);
            OBDUCK_CHECK_EQ(answers[0].status, static_cast<uint32_t>(StatusCode::OK));
        }
    }
}

OBDUCK_TEST(two_records_in_one_read_get_two_answers_in_order) {
    Rig rig;
    std::vector<uint8_t> stream = record_for(MessageType::HELLO, 21, hello_payload());
    const std::vector<uint8_t> second = record_for(MessageType::GET_STATUS, 22, {});
    stream.insert(stream.end(), second.begin(), second.end());
    rig.session->receive(stream.data(), stream.size());
    const std::vector<Answer> answers = parse(rig.output.written);
    OBDUCK_CHECK_EQ(answers.size(), std::size_t{2});
    if (answers.size() == 2) {
        OBDUCK_CHECK_EQ(answers[0].request_id, 21u);
        OBDUCK_CHECK_EQ(answers[1].request_id, 22u);
    }
    OBDUCK_CHECK(rig.output.flushes >= 1);
}

OBDUCK_TEST(garbage_before_a_record_is_discarded_and_the_record_still_answered) {
    Rig rig;
    std::vector<uint8_t> stream = {0x13, 0x37, 0x00, 0xFF, 0x41, 0x00};
    const std::vector<uint8_t> record = record_for(MessageType::HELLO, 31, hello_payload());
    stream.insert(stream.end(), record.begin(), record.end());
    rig.session->receive(stream.data(), stream.size());
    const std::vector<Answer> answers = parse(rig.output.written);
    OBDUCK_CHECK_EQ(answers.size(), std::size_t{1});
    if (answers.size() == 1) {
        OBDUCK_CHECK_EQ(answers[0].request_id, 31u);
    }
}

OBDUCK_TEST(a_connection_edge_discards_a_half_record_and_clears_the_negotiation) {
    Rig rig;
    send(*rig.session, record_for(MessageType::HELLO, 1, hello_payload()));
    OBDUCK_CHECK(rig.dispatcher->hello_completed());

    const std::vector<uint8_t> partial = record_for(MessageType::GET_STATUS, 2, {});
    rig.session->receive(partial.data(), partial.size() / 2);
    rig.session->set_connected(false);
    rig.session->set_connected(true);
    OBDUCK_CHECK(!rig.dispatcher->hello_completed());

    // The half record is gone: the next one parses from a clean slate.
    send(*rig.session, record_for(MessageType::HELLO, 3, hello_payload()));
    const std::vector<Answer> answers = parse(rig.output.written);
    OBDUCK_CHECK_EQ(answers.size(), std::size_t{2});
    if (answers.size() == 2) {
        OBDUCK_CHECK_EQ(answers[1].request_id, 3u);
    }
}

OBDUCK_TEST(staging_survives_a_connection_edge_as_the_transaction_id_requires) {
    Rig rig;
    const Provision provision;
    send(*rig.session, record_for(MessageType::HELLO, 1, hello_payload()));
    send(*rig.session, record_for(MessageType::BEGIN_PROVISION, 2, provision.begin()));
    OBDUCK_CHECK(rig.dispatcher->staging_active());
    rig.session->set_connected(false);
    rig.session->set_connected(true);
    OBDUCK_CHECK(rig.dispatcher->staging_active());
}

OBDUCK_TEST(a_reply_that_does_not_fit_is_held_whole_and_delivered_by_service) {
    Rig rig;
    rig.output.refuse_next = 1;
    send(*rig.session, record_for(MessageType::HELLO, 41, hello_payload()));
    OBDUCK_CHECK_EQ(rig.output.refused, 1);
    OBDUCK_CHECK(rig.session->holding_reply());
    OBDUCK_CHECK_EQ(rig.output.written.size(), std::size_t{0});

    rig.session->service();
    OBDUCK_CHECK(!rig.session->holding_reply());
    const std::vector<Answer> answers = parse(rig.output.written);
    OBDUCK_CHECK_EQ(answers.size(), std::size_t{1});
    if (answers.size() == 1) {
        OBDUCK_CHECK_EQ(answers[0].request_id, 41u);
    }
}

OBDUCK_TEST(a_stuck_ordinary_reply_is_replaced_by_a_newer_one_and_counted) {
    Rig rig;
    // The first reply refused, its retry refused, the newer reply refused too.
    rig.output.refuse_next = 3;
    send(*rig.session, record_for(MessageType::HELLO, 51, hello_payload()));
    send(*rig.session, record_for(MessageType::HELLO, 52, hello_payload()));
    OBDUCK_CHECK(rig.session->holding_reply());
    OBDUCK_CHECK_EQ(rig.session->dropped_replies(), 1u);
    rig.session->service();
    const std::vector<Answer> answers = parse(rig.output.written);
    OBDUCK_CHECK_EQ(answers.size(), std::size_t{1});
    if (answers.size() == 1) {
        OBDUCK_CHECK_EQ(answers[0].request_id, 52u);
    }
}

OBDUCK_TEST(the_restart_follows_the_commit_response_into_the_queue_never_before_it) {
    // Transaction step 6, end to end through the real dispatcher: RecordingOutput records
    // whether the session had already decided to restart at the instant the response was
    // queued. It must not have.
    Rig rig;
    const Provision provision;
    send_to_commit(rig, provision);
    OBDUCK_CHECK(!rig.session->restart_due());

    send(*rig.session, record_for(MessageType::COMMIT_PROVISION, 4, provision.commit()));
    OBDUCK_CHECK(!rig.output.restart_due_before_queue);
    OBDUCK_CHECK(rig.session->restart_due());

    const Answer last = last_answer(parse(rig.output.written));
    OBDUCK_CHECK_EQ(last.type, static_cast<uint16_t>(MessageType::COMMIT_PROVISION));
    OBDUCK_CHECK_EQ(last.status, static_cast<uint32_t>(StatusCode::OK));
}

OBDUCK_TEST(no_restart_while_the_commit_response_is_still_held_back) {
    Rig rig;
    const Provision provision;
    send_to_commit(rig, provision);

    rig.output.refuse_next = 2;
    send(*rig.session, record_for(MessageType::COMMIT_PROVISION, 4, provision.commit()));
    OBDUCK_CHECK(rig.session->holding_reply());
    OBDUCK_CHECK(!rig.session->restart_due());

    rig.session->service();                       // refused again
    OBDUCK_CHECK(!rig.session->restart_due());

    rig.session->service();                       // accepted
    OBDUCK_CHECK(!rig.session->holding_reply());
    OBDUCK_CHECK(rig.session->restart_due());
}

OBDUCK_TEST(a_refused_commit_and_a_repeated_commit_ask_for_no_restart) {
    {
        Rig rig;
        rig.activator.activate_ok = false;
        const Provision provision;
        send_to_commit(rig, provision);
        send(*rig.session, record_for(MessageType::COMMIT_PROVISION, 4, provision.commit()));
        const Answer last = last_answer(parse(rig.output.written));
        OBDUCK_CHECK(last.status != static_cast<uint32_t>(StatusCode::OK) && last.type != 0xFFFFu);
        OBDUCK_CHECK(!rig.session->restart_due());
    }
    {
        Rig rig;
        const Provision provision;
        send_to_commit(rig, provision);
        send(*rig.session, record_for(MessageType::COMMIT_PROVISION, 4, provision.commit()));
        OBDUCK_CHECK(rig.session->restart_due());

        // A rebuilt rig has no restart state; the same-boot repeat is covered in the
        // dispatcher suite. Here the point is the opposite direction: a Hello after a
        // restart request does not cancel it.
        send(*rig.session, record_for(MessageType::HELLO, 5, hello_payload()));
        OBDUCK_CHECK(rig.session->restart_due());
    }
}

OBDUCK_TEST(a_lost_connection_with_a_commit_response_held_restarts_rather_than_strand_the_config) {
    Rig rig;
    const Provision provision;
    send_to_commit(rig, provision);
    rig.output.refuse_next = 100;
    send(*rig.session, record_for(MessageType::COMMIT_PROVISION, 4, provision.commit()));
    OBDUCK_CHECK(!rig.session->restart_due());
    rig.session->set_connected(false);
    OBDUCK_CHECK(rig.session->restart_due());
    OBDUCK_CHECK(!rig.session->holding_reply());
}

OBDUCK_TEST(an_activation_response_is_not_displaced_by_a_later_reply) {
    Rig rig;
    const Provision provision;
    send_to_commit(rig, provision);
    rig.output.refuse_next = 1;
    send(*rig.session, record_for(MessageType::COMMIT_PROVISION, 4, provision.commit()));
    OBDUCK_CHECK(rig.session->holding_reply());

    // A newer ordinary reply arrives while the activation response is stuck. Dropping the
    // activation response would strand the step-6 restart, so the newcomer is dropped.
    rig.output.refuse_next = 1;
    send(*rig.session, record_for(MessageType::GET_STATUS, 5, {}));
    OBDUCK_CHECK_EQ(rig.session->dropped_replies(), 1u);

    rig.session->service();
    OBDUCK_CHECK(rig.session->restart_due());
    const std::vector<Answer> answers = parse(rig.output.written);
    const auto found = std::find_if(answers.begin(), answers.end(), [](const Answer& answer) {
        return answer.type == static_cast<uint16_t>(MessageType::COMMIT_PROVISION);
    });
    OBDUCK_CHECK(found != answers.end());
}

// --- live telemetry ---------------------------------------------------------------------------
//
// docs/17: "Backpressure drops intermediate live events rather than blocking acquisition or
// radio RT; the next event is current state." The session is what turns the dispatcher's
// latest pending event into a record on the wire.

namespace {

struct TelemetryRig {
    MemoryStagingStore<STAGING_BYTES> staging;
    ByteDigest digest;
    AcceptingActivator activator;
    std::unique_ptr<Dispatcher> dispatcher;
    RecordingOutput output;
    std::unique_ptr<ProductSession> session;

    TelemetryRig() {
        DispatcherConfig config;
        config.origin = TransportOrigin::LOCAL_USB;
        config.device.kind = DEVICE_ROLE_BRIDGE;
        config.device.hardware_revision.assign("rig");
        config.device.firmware_version.assign("t");
        const uint8_t mac[6] = {0x02, 1, 2, 3, 4, 5};
        config.device.factory_wifi_mac.assign(mac, 6);
        uint8_t dictionary[32];
        std::memset(dictionary, 0x5a, sizeof(dictionary));
        config.device.dictionary_sha256.assign(dictionary, sizeof(dictionary));
        // A provisioned Bridge: one with no valid configuration refuses a subscription (D-090).
        uint8_t project[16];
        std::memset(project, 0xa5, sizeof(project));
        config.device.project_id.assign(project, sizeof(project));
        config.staging = &staging;
        config.digest = &digest;
        config.activator = &activator;
        dispatcher.reset(new Dispatcher(config));
        session.reset(new ProductSession(*dispatcher, output));
    }

    void subscribe() {
        send(*session, record_for(MessageType::HELLO, 1, hello_payload()));
        SubscribeTelemetryRequest request;
        request.requested_hz = 20;
        std::vector<uint8_t> payload(MAX_PROVISION_REQUEST_ENCODED, 0);
        std::size_t length = 0;
        encode_subscribe_telemetry_request(request, payload.data(), payload.size(), length);
        payload.resize(length);
        send(*session, record_for(MessageType::SUBSCRIBE_TELEMETRY, 2, payload));
    }
};

TelemetryEvent event_with(float value) {
    TelemetryEvent event;
    event.monotonic_us = 99;
    event.signal_count = 1;
    event.signals[0].value = value;
    event.signals[0].valid = true;
    return event;
}

std::vector<Answer> events_in(const std::vector<Answer>& answers) {
    std::vector<Answer> events;
    for (const Answer& answer : answers) {
        if (answer.type == static_cast<uint16_t>(MessageType::TELEMETRY_EVENT)) {
            events.push_back(answer);
        }
    }
    return events;
}

}  // namespace

OBDUCK_TEST(service_sends_the_pending_telemetry_event_to_a_subscriber) {
    TelemetryRig rig;
    rig.subscribe();
    rig.dispatcher->telemetry().publish(event_with(7.5f));
    rig.session->service();

    const std::vector<Answer> events = events_in(parse(rig.output.written));
    OBDUCK_CHECK_EQ(events.size(), std::size_t{1});
    if (events.size() == 1) {
        TelemetryEvent decoded;
        OBDUCK_CHECK(decode_telemetry_event(events[0].payload.data(), events[0].payload.size(), decoded));
        OBDUCK_CHECK_EQ(decoded.signal_count, std::size_t{1});
        OBDUCK_CHECK(decoded.signals[0].value == 7.5f);
        OBDUCK_CHECK_EQ(events[0].request_id, 0u);
    }

    // Nothing new pending: nothing more sent.
    rig.session->service();
    OBDUCK_CHECK_EQ(events_in(parse(rig.output.written)).size(), std::size_t{1});
}

OBDUCK_TEST(no_event_is_sent_without_a_subscription) {
    TelemetryRig rig;
    send(*rig.session, record_for(MessageType::HELLO, 1, hello_payload()));
    rig.dispatcher->telemetry().publish(event_with(1.0f));
    rig.session->service();
    OBDUCK_CHECK(events_in(parse(rig.output.written)).empty());
}

OBDUCK_TEST(an_event_the_queue_cannot_take_is_dropped_not_held) {
    // A held reply is retried; a telemetry event is not, because the next one is current
    // state. A reply waiting for room also goes before any event.
    TelemetryRig rig;
    rig.subscribe();
    rig.dispatcher->telemetry().publish(event_with(1.0f));
    rig.output.refuse_next = 1;
    rig.session->service();
    OBDUCK_CHECK(!rig.session->holding_reply());
    OBDUCK_CHECK_EQ(rig.session->dropped_events(), 1u);

    rig.dispatcher->telemetry().publish(event_with(2.0f));
    rig.session->service();
    const std::vector<Answer> events = events_in(parse(rig.output.written));
    OBDUCK_CHECK_EQ(events.size(), std::size_t{1});
}

OBDUCK_TEST(a_held_reply_goes_before_any_event) {
    TelemetryRig rig;
    rig.subscribe();
    rig.output.refuse_next = 1;
    send(*rig.session, record_for(MessageType::GET_STATUS, 9, {}));
    OBDUCK_CHECK(rig.session->holding_reply());
    rig.dispatcher->telemetry().publish(event_with(3.0f));
    rig.session->service();
    const std::vector<Answer> answers = parse(rig.output.written);
    OBDUCK_CHECK(answers.size() >= 2);
    if (answers.size() >= 2) {
        OBDUCK_CHECK_EQ(answers[answers.size() - 2].request_id, 9u);
        OBDUCK_CHECK_EQ(answers.back().type, static_cast<uint16_t>(MessageType::TELEMETRY_EVENT));
    }
}
