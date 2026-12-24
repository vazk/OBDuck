#pragma once

// A Hub with both of its command doors, for the host tests of ExecuteCommand and the radio's
// CommandRequest (MVP-PLAN.md step 7, D-082, D-083).
//
// One boot of a Hub: usb_protocol's real Dispatcher, whose executor is the Hub's real
// HubCommands driving the real RT publisher on link_loopback, and ctl_dispatch's real
// CtlDispatcher, both checking through the one boot_identity::CommandTarget the caller owns, as
// the Hub's two dispatchers share one. The caller keeps the target across boots, so the clear at
// boot is the only thing that can empty its cache.
//
// The Hub does not answer ctl yet (WP4), so the radio's StatusProvider is the rig's: it reports
// what the USB dispatcher's GetStatus reports, read from the same state.
//
// Test-support only. It uses std::vector and std::string, which firmware code must not. The keys
// and the Hub's own identifiers are arbitrary test bytes; a Hub uses only the keys in its
// provisioned bundle (D-060).

#include "obduck/hub_runtime/commands.hpp"
#include "obduck/hub_runtime/telemetry_view.hpp"

#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/ctl_dispatch/dispatcher.hpp"
#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/product_stack/telemetry_layout.hpp"
#include "obduck/product_stack/topic_plan.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "control.pb.h"
#include "pb_encode.h"

#include <array>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace obduck {
namespace hub_runtime {
namespace test_support {

const link::Address RIG_HUB_MAC = {{0x02, 0xaa, 0x00, 0x00, 0x00, 0x01}};

inline std::array<uint8_t, 16> bytes16(uint8_t seed) {
    std::array<uint8_t, 16> bytes = {};
    for (std::size_t index = 0; index < bytes.size(); index = index + 1) {
        bytes[index] = static_cast<uint8_t>(seed + index);
    }
    return bytes;
}

inline std::string committed_dictionary() {
    const std::string path =
        std::string(vectors::testvectors_directory()) + "/../generated/sigdict_canonical_v1.txt";
    std::ifstream file(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

class MemoryEpochStore : public wire::EpochStore {
public:
    wire::EpochLoad load_epoch(uint16_t& epoch_out) override {
        epoch_out = epoch;
        return wire::EpochLoad::FOUND;
    }
    bool store_epoch(uint16_t value) override {
        epoch = value;
        return true;
    }
    uint16_t epoch = 5;
};

inline radio_session::SessionConfig session_config(uint8_t address) {
    radio_session::SessionConfig config;
    config.own_address = address;
    for (std::size_t index = 0; index < config.project_id.size(); index = index + 1) {
        config.project_id[index] = static_cast<uint8_t>(0x40 + index);
        config.own_device_id[index] = static_cast<uint8_t>(address + index);
    }
    for (std::size_t index = 0; index < config.broadcast_key.size(); index = index + 1) {
        config.broadcast_key[index] = static_cast<uint8_t>(0x70 + index);
    }
    return config;
}

// GetStatus's live half over USB, as hub_radio.cpp gives it: streaming while RT frames go out.
class PublisherStatus : public usb_protocol::StatusSource {
public:
    explicit PublisherStatus(const rt_publisher::HubPublisher& publisher) : publisher_(publisher) {}
    usb_protocol::LiveStatus live_status() const override {
        usb_protocol::LiveStatus live;
        live.streaming = publisher_.streaming();
        return live;
    }

private:
    const rt_publisher::HubPublisher& publisher_;
};

// The committed dictionary, read once: the publisher's plan and the view's layout, whose topic
// is the one telemetry plan the Hub holds (docs/17).
struct Dictionary {
    rt_publisher::TopicPlan plan;
    TelemetryLayout layout;
    bool read = false;

    Dictionary() {
        const std::string text = committed_dictionary();
        const uint8_t* bytes = reinterpret_cast<const uint8_t*>(text.data());
        read = product_stack::topic_plan_from_dictionary(bytes, text.size(), plan) ==
                   product_stack::PlanStatus::OK &&
               product_stack::telemetry_layout_from_dictionary(bytes, text.size(), layout) ==
                   product_stack::PlanStatus::OK;
    }
};

// One Hub boot: `target` begun again with `nonce`, or with none when the draw failed; RT
// started with logging stopped; `state_revision`; `project_revision` active with the
// dictionary's plan; and a new USB connection that has not said Hello.
class HubRig : public ctl_dispatch::StatusProvider {
public:
    HubRig(boot_identity::CommandTarget& target, const Dictionary& dictionary,
           uint32_t project_revision, uint32_t state_revision, const uint8_t* nonce)
        : target_(target) {
        session_.configure(session_config(rt_publisher::HUB_ADDRESS));
        sequencer_.begin_boot(epochs_);

        boot_identity::BootNonce boot_nonce = boot_identity::ZERO_BOOT_NONCE;
        if (nonce != nullptr) {
            std::memcpy(boot_nonce.data(), nonce, boot_nonce.size());
        }
        // A failed draw is the all-zero nonce product_stack passes on, which begin_boot()
        // refuses: the target then reports a fault and accepts no command (D-045).
        const bool began = target_.begin_boot(boot_nonce);
        nonce_ok_ = (nonce != nullptr) == began;

        commands_.set_plan(dictionary.layout.topic_id);

        config_.origin = usb_protocol::TransportOrigin::LOCAL_USB;
        config_.device.kind = usb_protocol::DEVICE_ROLE_HUB;
        config_.device.project_revision = project_revision;
        config_.device.state_revision = state_revision;
        config_.device.project_id.assign(session_.config().project_id.data(),
                                         session_.config().project_id.size());
        config_.device.device_id.assign(session_.config().own_device_id.data(),
                                        session_.config().own_device_id.size());
        config_.device.boot_nonce.assign(boot_nonce.data(), boot_nonce.size());
        config_.status_source = &status_;
        config_.command_target = &target_;
        config_.command_executor = &commands_;
        usb_.reset(new usb_protocol::Dispatcher(config_));
        radio_.reset(new ctl_dispatch::CtlDispatcher(target_, *this));

        rt_publisher::HubIdentity identity;
        identity.project_id = session_.config().project_id;
        identity.hub_device_id = session_.config().own_device_id;
        identity.project_revision = project_revision;
        identity.espnow_channel = 6;
        std::memcpy(identity.boot_nonce.data(), boot_nonce.data(), identity.boot_nonce.size());
        publisher_.set_state_revision(state_revision);
        ready_ = dictionary.read && source_.attach(dictionary.plan) && publisher_.start(identity, 0);
    }

    // What the Hub's radio GetStatus reports: the state the USB dispatcher's GetStatus reads.
    void fill_status(obduck_ctl_StatusReport& report) override {
        const usb_protocol::DeviceState& device = usb_->device();
        report.project_id.size = static_cast<pb_size_t>(device.project_id.length());
        std::memcpy(report.project_id.bytes, device.project_id.data(), device.project_id.length());
        report.hub_device_id.size = static_cast<pb_size_t>(device.device_id.length());
        std::memcpy(report.hub_device_id.bytes, device.device_id.data(),
                    device.device_id.length());
        report.project_revision = device.project_revision;
        report.state_revision = device.state_revision;
        report.streaming = publisher_.streaming();
        report.logging = device.logging;
    }

    // Booted as asked: the publisher started, and the target has the nonce it was given.
    bool ready() const {
        return ready_ && nonce_ok_;
    }

    usb_protocol::Dispatcher& usb() {
        return *usb_;
    }

    ctl_dispatch::CtlDispatcher& radio() {
        return *radio_;
    }

    bool streaming() const {
        return publisher_.streaming();
    }

    bool streaming_requested() const {
        return publisher_.streaming_requested();
    }

    bool logging() const {
        return usb_->device().logging;
    }

    uint32_t state_revision() const {
        return usb_->device().state_revision;
    }

private:
    boot_identity::CommandTarget& target_;
    link_loopback::LoopbackNetwork network_;
    link_loopback::LoopbackLink hub_link_{network_, RIG_HUB_MAC};
    MemoryEpochStore epochs_;
    wire::NonceSequencer sequencer_;
    radio_session::RadioSession session_{hub_link_, sequencer_};
    rt_publisher::SimulatedTopic source_;
    rt_publisher::HubPublisher publisher_{session_, source_};
    HubCommands commands_{publisher_};
    PublisherStatus status_{publisher_};
    usb_protocol::DispatcherConfig config_;
    std::unique_ptr<usb_protocol::Dispatcher> usb_;
    std::unique_ptr<ctl_dispatch::CtlDispatcher> radio_;
    bool ready_ = false;
    bool nonce_ok_ = false;
};

// --- the USB door ------------------------------------------------------------------------------

inline std::vector<uint8_t> usb_request_record(uint16_t message_type, uint32_t request_id,
                                               const std::vector<uint8_t>& payload) {
    usb_protocol::UsbHeader header;
    header.message_type = message_type;
    header.flags = usb_protocol::FLAG_REQUEST;
    header.request_id = request_id;
    header.payload_length = static_cast<uint32_t>(payload.size());
    std::vector<uint8_t> wire(usb_protocol::MAX_WIRE_RECORD_SIZE, 0);
    wire.resize(usb_protocol::encode_record(header, payload.empty() ? nullptr : payload.data(),
                                            payload.size(), wire.data(), wire.size()));
    return wire;
}

// A record fed byte by byte into the dispatcher, as a serial reader sees it. Allocates nothing;
// the reply points into the dispatcher until its next call.
inline usb_protocol::Dispatcher::Reply deliver_usb(usb_protocol::Dispatcher& dispatcher,
                                                   const std::vector<uint8_t>& record,
                                                   usb_protocol::PeerRole role) {
    usb_protocol::RecordReceiver receiver;
    usb_protocol::ReceiveOutcome final_outcome;
    for (const uint8_t byte : record) {
        const usb_protocol::ReceiveOutcome outcome = receiver.push(byte);
        if (outcome.status != usb_protocol::ReceiveStatus::NEED_MORE) {
            final_outcome = outcome;
        }
    }
    usb_protocol::PeerContext peer;
    peer.role = role;
    peer.transport_authenticated = true;
    return dispatcher.handle(final_outcome, peer);
}

// The reply record as it would leave on the wire, or nothing.
inline std::vector<uint8_t> ask_usb(usb_protocol::Dispatcher& dispatcher, uint16_t message_type,
                                    uint32_t request_id, const std::vector<uint8_t>& payload,
                                    usb_protocol::PeerRole role) {
    const usb_protocol::Dispatcher::Reply reply =
        deliver_usb(dispatcher, usb_request_record(message_type, request_id, payload), role);
    if (!reply.has_record) {
        return std::vector<uint8_t>();
    }
    return std::vector<uint8_t>(reply.record, reply.record + reply.record_length);
}

// A reply record's header and payload.
struct UsbReply {
    usb_protocol::UsbHeader header;
    std::vector<uint8_t> payload;
};

// False when `record` is not exactly one valid record.
inline bool read_usb_reply(const uint8_t* record, std::size_t length, UsbReply& out) {
    usb_protocol::RecordReceiver receiver;
    std::size_t records = 0;
    for (std::size_t index = 0; index < length; index = index + 1) {
        const usb_protocol::ReceiveOutcome outcome = receiver.push(record[index]);
        if (outcome.status == usb_protocol::ReceiveStatus::RECORD) {
            records = records + 1;
            out.header = outcome.validation.header;
            out.payload.assign(outcome.validation.payload,
                               outcome.validation.payload + outcome.validation.payload_length);
        } else if (outcome.status != usb_protocol::ReceiveStatus::NEED_MORE) {
            return false;
        }
    }
    return records == 1;
}

inline bool read_usb_reply(const std::vector<uint8_t>& record, UsbReply& out) {
    return read_usb_reply(record.data(), record.size(), out);
}

// Hello from the Console on the current connection; true when it is answered OK.
inline bool complete_hello(usb_protocol::Dispatcher& dispatcher) {
    usb_protocol::HelloRequest request;
    request.console_protocol_major = usb_protocol::PROTOCOL_MAJOR;
    uint8_t buffer[usb_protocol::MAX_HELLO_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    if (!usb_protocol::encode_hello_request(request, buffer, sizeof(buffer), length)) {
        return false;
    }
    const std::vector<uint8_t> record =
        ask_usb(dispatcher, static_cast<uint16_t>(usb_protocol::MessageType::HELLO), 0x7001,
                std::vector<uint8_t>(buffer, buffer + length), usb_protocol::PeerRole::CONSOLE);
    UsbReply reply;
    usb_protocol::ResponseStatus preamble;
    return read_usb_reply(record, reply) &&
           usb_protocol::decode_response_preamble(reply.payload.data(), reply.payload.size(),
                                                  preamble) &&
           preamble.status == static_cast<uint32_t>(usb_protocol::StatusCode::OK) &&
           dispatcher.hello_completed();
}

// --- the radio door ----------------------------------------------------------------------------

// `payload` as the body of a CtlEnvelope of type COMMAND_REQUEST, built with nanopb directly so a
// fault shared by the component's own encoder and decoder cannot hide. Empty when it does not fit.
inline std::vector<uint8_t> command_envelope(const std::vector<uint8_t>& payload, bool critical) {
    std::unique_ptr<obduck_ctl_CtlEnvelope> envelope(new obduck_ctl_CtlEnvelope);
    *envelope = obduck_ctl_CtlEnvelope_init_zero;
    envelope->msg_type = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_REQUEST;
    envelope->critical = critical;
    if (payload.size() > sizeof(envelope->body.bytes)) {
        return std::vector<uint8_t>();
    }
    envelope->body.size = static_cast<pb_size_t>(payload.size());
    if (!payload.empty()) {
        std::memcpy(envelope->body.bytes, payload.data(), payload.size());
    }
    std::vector<uint8_t> message(ctl_transport::MAX_MESSAGE_BYTES, 0);
    pb_ostream_t stream = pb_ostream_from_buffer(message.data(), message.size());
    if (!pb_encode(&stream, obduck_ctl_CtlEnvelope_fields, envelope.get())) {
        return std::vector<uint8_t>();
    }
    message.resize(stream.bytes_written);
    return message;
}

// How the dispatcher answered: a response of `length` bytes in the caller's buffer, or a close.
struct RadioOutcome {
    bool responded = false;
    bool refused = false;
    int close_code = -1;
    std::size_t length = 0;
};

// A whole request from `peer`, as ctl_transport hands one up. Allocates nothing.
inline RadioOutcome deliver_radio(ctl_dispatch::CtlDispatcher& dispatcher,
                                  const radio_session::Peer& peer,
                                  const std::vector<uint8_t>& message, bool critical,
                                  uint8_t* buffer, std::size_t capacity) {
    ctl_transport::Reply reply(buffer, capacity);
    ctl_transport::Request request;
    request.peer = &peer;
    request.stream_id = 0x0901;
    request.critical = critical;
    request.message = message.data();
    request.length = message.size();
    request.now_us = 1000000;
    dispatcher.on_request(request, reply);

    RadioOutcome outcome;
    outcome.refused = reply.refused();
    outcome.close_code = static_cast<int>(reply.code());
    outcome.responded = reply.answered() && !reply.refused();
    outcome.length = outcome.responded ? reply.length() : 0;
    return outcome;
}

}  // namespace test_support
}  // namespace hub_runtime
}  // namespace obduck
