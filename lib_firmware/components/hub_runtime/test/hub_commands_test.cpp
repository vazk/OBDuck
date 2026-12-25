// ExecuteCommand on the Hub, end to end (MVP-PLAN.md step 7, D-082).
//
// A Console's records go through the real usb_protocol dispatcher and the real
// boot_identity::CommandTarget into HubCommands, which drives the Hub's real RT publisher on a
// link_loopback medium. A listener on that medium sees what the Gauges would: the RT frames and
// the StatusBeacons. So "SetStreaming{false} stops RT" is checked on the air, not on a flag.
//
// The keys are arbitrary test bytes. A Hub uses only the keys in its provisioned bundle
// (D-060).

#include "obduck/hub_runtime/commands.hpp"
#include "obduck/hub_runtime/telemetry_view.hpp"

#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/product_stack/telemetry_layout.hpp"
#include "obduck/product_stack/topic_plan.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <array>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

using namespace obduck;
using usb_protocol::CommandKind;
using usb_protocol::CommandRequest;
using usb_protocol::DetailCode;
using usb_protocol::ExecuteCommandResponse;
using usb_protocol::StatusCode;

namespace {

const link::Address HUB_MAC = {{0x02, 0xaa, 0x00, 0x00, 0x00, 0x01}};
const link::Address LISTENER_MAC = {{0x02, 0xcc, 0x00, 0x00, 0x00, 0x30}};

constexpr uint32_t PROJECT_REVISION = 2;

std::array<uint8_t, 16> bytes16(uint8_t seed) {
    std::array<uint8_t, 16> bytes = {};
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<uint8_t>(seed + index);
    }
    return bytes;
}

const std::array<uint8_t, 16> CONSOLE_ID = bytes16(0xc0);
const std::array<uint8_t, 16> BOOT_1 = bytes16(0xb1);
const std::array<uint8_t, 16> BOOT_2 = bytes16(0x52);
const std::array<uint8_t, 16> ZERO_NONCE = {};

std::string committed_dictionary() {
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

radio_session::SessionConfig session_config(uint8_t address) {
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

// What the Gauges would see.
class Listener : public radio_session::Receiver {
public:
    void on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) override {
        (void)meta;
        (void)body;
        frames = frames + 1;
    }
    void on_project_beacon(const radio_session::RxMeta& meta, const beacon::ProjectBeacon& body) override {
        (void)meta;
        (void)body;
    }
    void on_status_beacon(const radio_session::RxMeta& meta, const beacon::StatusBeacon& body) override {
        (void)meta;
        status_beacons.push_back(body);
        status_beacon_ms.push_back(now_ms);
    }

    uint64_t now_ms = 0;
    std::size_t frames = 0;
    std::vector<beacon::StatusBeacon> status_beacons;
    std::vector<uint64_t> status_beacon_ms;
};

// GetStatus's live half, as hub_radio.cpp gives it: streaming while RT frames go out.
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

// A Console that never reads, so the view keeps publishing into the void.
class CountingOutlet : public hub_runtime::TelemetryOutlet {
public:
    uint32_t granted_hz() const override {
        return 10;
    }
    void publish(const usb_protocol::TelemetryEvent& event) override {
        last = event;
        events = events + 1;
    }
    usb_protocol::TelemetryEvent last;
    std::size_t events = 0;
};

struct Answer {
    bool has_record = false;
    std::vector<uint8_t> record;
    ExecuteCommandResponse response;
};

// One Hub boot: the publisher on the air, the Console's dispatcher, and the boot's target.
struct HubBoot {
    link_loopback::LoopbackNetwork network;
    link_loopback::LoopbackLink hub_link{network, HUB_MAC};
    link_loopback::LoopbackLink listener_link{network, LISTENER_MAC};
    MemoryEpochStore hub_epochs;
    MemoryEpochStore listener_epochs;
    wire::NonceSequencer hub_sequencer;
    wire::NonceSequencer listener_sequencer;
    radio_session::RadioSession session{hub_link, hub_sequencer};
    radio_session::RadioSession listener_session{listener_link, listener_sequencer};
    Listener listener;
    rt_publisher::SimulatedTopic source;
    rt_publisher::HubPublisher publisher{session, source};
    rt_publisher::TopicPlan plan;
    hub_runtime::TelemetryLayout layout;
    CountingOutlet outlet;
    hub_runtime::HubTelemetry view{outlet};
    hub_runtime::HubCommands commands{publisher};
    PublisherStatus status{publisher};
    boot_identity::CommandTarget target;
    usb_protocol::DispatcherConfig config;
    std::unique_ptr<usb_protocol::Dispatcher> dispatcher;
    uint64_t now_ms = 0;
    bool ready = false;

    // `start_radio` false is a Hub whose radio never started: unprovisioned, or NVS failed.
    explicit HubBoot(const std::array<uint8_t, 16>& boot_nonce, bool start_radio = true) {
        session.configure(session_config(rt_publisher::HUB_ADDRESS));
        listener_session.configure(session_config(0x30));
        listener_session.set_receiver(&listener);
        hub_sequencer.begin_boot(hub_epochs);
        const std::string dictionary = committed_dictionary();
        const uint8_t* text = reinterpret_cast<const uint8_t*>(dictionary.data());
        const bool plans_read =
            product_stack::topic_plan_from_dictionary(text, dictionary.size(), plan) ==
                product_stack::PlanStatus::OK &&
            product_stack::telemetry_layout_from_dictionary(text, dictionary.size(), layout) ==
                product_stack::PlanStatus::OK;
        usb_protocol::Sha256 hash;
        const std::array<uint8_t, 16> half = bytes16(0xd0);
        uint8_t digest[32] = {};
        for (std::size_t index = 0; index < 32; index = index + 1) {
            digest[index] = half[index % 16];
        }
        hash.assign(digest, sizeof(digest));
        commands.set_plan(layout.topic_id);

        target.begin_boot(boot_nonce);
        config.origin = usb_protocol::TransportOrigin::LOCAL_USB;
        config.device.kind = usb_protocol::DEVICE_ROLE_HUB;
        config.device.project_revision = PROJECT_REVISION;
        const std::array<uint8_t, 16> project = bytes16(0xa0);
        config.device.project_id.assign(project.data(), project.size());
        config.device.boot_nonce.assign(boot_nonce.data(), boot_nonce.size());
        config.status_source = &status;
        config.command_target = &target;
        config.command_executor = &commands;
        dispatcher.reset(new usb_protocol::Dispatcher(config));
        hello();

        bool started = true;
        if (start_radio) {
            publisher.set_observer(&view);
            rt_publisher::HubIdentity identity;
            identity.project_id = session.config().project_id;
            identity.hub_device_id = session.config().own_device_id;
            identity.project_revision = PROJECT_REVISION;
            identity.espnow_channel = 6;
            started = source.attach(plan) && view.attach(layout, hash) && publisher.start(identity, 0);
        }
        ready = plans_read && started;
    }

    void hello() {
        usb_protocol::HelloRequest request;
        request.console_protocol_major = usb_protocol::PROTOCOL_MAJOR;
        uint8_t buffer[usb_protocol::MAX_HELLO_REQUEST_ENCODED] = {};
        std::size_t length = 0;
        usb_protocol::encode_hello_request(request, buffer, sizeof(buffer), length);
        exchange(static_cast<uint16_t>(usb_protocol::MessageType::HELLO), 0x7001, buffer, length,
                 usb_protocol::PeerRole::CONSOLE);
    }

    // The publisher's 5 ms tick until `to_ms`, as hub_radio.cpp runs it.
    void run_until(uint64_t to_ms) {
        while (now_ms + 5 <= to_ms) {
            now_ms = now_ms + 5;
            listener.now_ms = now_ms;
            publisher.tick(now_ms * 1000u);
            network.pump();
        }
    }

    Answer exchange(uint16_t message_type, uint32_t request_id, const uint8_t* payload,
                    std::size_t length, usb_protocol::PeerRole role) {
        usb_protocol::UsbHeader header;
        header.message_type = message_type;
        header.flags = usb_protocol::FLAG_REQUEST;
        header.request_id = request_id;
        header.payload_length = static_cast<uint32_t>(length);
        std::vector<uint8_t> wire(usb_protocol::MAX_WIRE_RECORD_SIZE, 0);
        wire.resize(usb_protocol::encode_record(header, payload, length, wire.data(), wire.size()));
        usb_protocol::RecordReceiver receiver;
        usb_protocol::ReceiveOutcome final_outcome;
        for (const uint8_t byte : wire) {
            const usb_protocol::ReceiveOutcome outcome = receiver.push(byte);
            if (outcome.status != usb_protocol::ReceiveStatus::NEED_MORE) {
                final_outcome = outcome;
            }
        }
        usb_protocol::PeerContext peer;
        peer.role = role;
        peer.transport_authenticated = true;
        const usb_protocol::Dispatcher::Reply reply = dispatcher->handle(final_outcome, peer);
        Answer answer;
        if (!reply.has_record) {
            return answer;
        }
        answer.has_record = true;
        answer.record.assign(reply.record, reply.record + reply.record_length);
        usb_protocol::RecordReceiver reply_receiver;
        usb_protocol::ReceiveOutcome reply_outcome;
        for (const uint8_t byte : answer.record) {
            const usb_protocol::ReceiveOutcome outcome = reply_receiver.push(byte);
            if (outcome.status != usb_protocol::ReceiveStatus::NEED_MORE) {
                reply_outcome = outcome;
            }
        }
        usb_protocol::decode_execute_command_response(reply_outcome.validation.payload,
                                                      reply_outcome.validation.payload_length,
                                                      answer.response);
        return answer;
    }

    Answer send(const CommandRequest& request,
                usb_protocol::PeerRole role = usb_protocol::PeerRole::CONSOLE) {
        uint8_t buffer[usb_protocol::MAX_COMMAND_REQUEST_ENCODED] = {};
        std::size_t length = 0;
        usb_protocol::encode_command_request(request, buffer, sizeof(buffer), length);
        return exchange(static_cast<uint16_t>(usb_protocol::MessageType::EXECUTE_COMMAND),
                        request.request_id, buffer, length, role);
    }
};

CommandRequest command(CommandKind kind, uint32_t request_id,
                       const std::array<uint8_t, 16>& nonce = BOOT_1) {
    CommandRequest request;
    request.sender_id.assign(CONSOLE_ID.data(), CONSOLE_ID.size());
    request.request_id = request_id;
    request.project_revision = PROJECT_REVISION;
    request.boot_nonce.assign(nonce.data(), nonce.size());
    request.kind = kind;
    return request;
}

CommandRequest set_streaming(bool enabled, uint32_t request_id,
                             const std::array<uint8_t, 16>& nonce = BOOT_1) {
    CommandRequest request = command(CommandKind::SET_STREAMING, request_id, nonce);
    request.enabled = enabled;
    return request;
}

uint32_t status_of(const Answer& answer) {
    return answer.response.status.status;
}

constexpr uint32_t OK = static_cast<uint32_t>(StatusCode::OK);
constexpr uint32_t WRONG_STATE = static_cast<uint32_t>(StatusCode::WRONG_STATE);

bool streaming_flag(const beacon::StatusBeacon& body) {
    return (body.status_flags & beacon::STATUS_FLAG_STREAMING) != 0;
}

}  // namespace

OBDUCK_TEST(set_streaming_false_stops_rt_while_the_beacons_continue_and_say_so) {
    HubBoot hub(BOOT_1);
    OBDUCK_CHECK(hub.ready);
    hub.run_until(500);
    OBDUCK_CHECK(hub.listener.frames > 0);
    OBDUCK_CHECK(!hub.listener.status_beacons.empty());
    OBDUCK_CHECK(streaming_flag(hub.listener.status_beacons.back()));

    const Answer answer = hub.send(set_streaming(false, 0x200));
    OBDUCK_CHECK_EQ(status_of(answer), OK);
    OBDUCK_CHECK_EQ(answer.response.result.state_revision, 1u);
    const std::size_t frames = hub.listener.frames;
    const std::size_t beacons = hub.listener.status_beacons.size();
    const std::size_t events = hub.outlet.events;

    hub.run_until(3000);
    // No RT on the air from the next tick on.
    OBDUCK_CHECK_EQ(hub.listener.frames, frames);
    // The StatusBeacon continues: one at once for the change, then every second, each saying
    // RT is stopped and carrying the new state revision.
    OBDUCK_CHECK(hub.listener.status_beacons.size() >= beacons + 3);
    OBDUCK_CHECK_EQ(hub.listener.status_beacon_ms[beacons], uint64_t{505});
    for (std::size_t index = beacons; index < hub.listener.status_beacons.size(); index = index + 1) {
        OBDUCK_CHECK(!streaming_flag(hub.listener.status_beacons[index]));
        OBDUCK_CHECK_EQ(hub.listener.status_beacons[index].state_revision, 1u);
        OBDUCK_CHECK_EQ(hub.listener.status_beacons[index].can_mode, uint8_t{0});
    }

    // Status stays available and says so.
    const Answer status = hub.send(command(CommandKind::GET_STATUS, 0x201, ZERO_NONCE));
    OBDUCK_CHECK_EQ(status_of(status), OK);
    OBDUCK_CHECK(!status.response.report.streaming);
    OBDUCK_CHECK(!status.response.report.logging);
    OBDUCK_CHECK_EQ(status.response.report.state_revision, 1u);

    // Acquisition is not RT: the Console's view of it keeps coming, and stays fresh.
    OBDUCK_CHECK(hub.outlet.events > events);
    OBDUCK_CHECK(hub.outlet.last.signal_count > 0 && hub.outlet.last.signals[0].valid);
}

OBDUCK_TEST(set_streaming_true_resumes_rt) {
    HubBoot hub(BOOT_1);
    OBDUCK_CHECK(hub.ready);
    hub.run_until(200);
    OBDUCK_CHECK_EQ(status_of(hub.send(set_streaming(false, 0x210))), OK);
    hub.run_until(1000);
    const std::size_t stopped_frames = hub.listener.frames;

    const Answer answer = hub.send(set_streaming(true, 0x211));
    OBDUCK_CHECK_EQ(status_of(answer), OK);
    OBDUCK_CHECK_EQ(answer.response.result.state_revision, 2u);
    hub.run_until(2000);
    OBDUCK_CHECK(hub.listener.frames > stopped_frames + 40);
    OBDUCK_CHECK(streaming_flag(hub.listener.status_beacons.back()));
    OBDUCK_CHECK_EQ(hub.listener.status_beacons.back().state_revision, 2u);
    OBDUCK_CHECK(hub.send(command(CommandKind::GET_STATUS, 0x212)).response.report.streaming);
}

OBDUCK_TEST(asking_for_the_state_already_asked_for_changes_nothing) {
    HubBoot hub(BOOT_1);
    OBDUCK_CHECK(hub.ready);
    hub.run_until(100);
    const std::size_t beacons_before = hub.listener.status_beacons.size();
    const Answer answer = hub.send(set_streaming(true, 0x220));
    OBDUCK_CHECK_EQ(status_of(answer), OK);
    OBDUCK_CHECK_EQ(answer.response.result.state_revision, 0u);
    hub.run_until(200);
    // No state change, so no immediate beacon either.
    OBDUCK_CHECK_EQ(hub.listener.status_beacons.size(), beacons_before);
}

OBDUCK_TEST(a_retried_stop_after_a_restart_is_answered_from_the_record_and_never_stops_rt_again) {
    // Step 7's exit: "A Console retry of the same request_id returns the recorded result and
    // does not apply twice". The stop, a restart, then the stop's retry arriving late.
    HubBoot hub(BOOT_1);
    OBDUCK_CHECK(hub.ready);
    hub.run_until(200);
    const CommandRequest stop = set_streaming(false, 0x230);
    const Answer first = hub.send(stop);
    OBDUCK_CHECK_EQ(status_of(hub.send(set_streaming(true, 0x231))), OK);
    hub.run_until(500);

    const Answer retry = hub.send(stop);
    OBDUCK_CHECK(retry.record == first.record);
    const std::size_t frames = hub.listener.frames;
    hub.run_until(1500);
    OBDUCK_CHECK(hub.listener.frames > frames + 40);
    OBDUCK_CHECK(hub.publisher.streaming());
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 2u);

    // The same retry after the cable was pulled and put back.
    hub.dispatcher->connection_reset();
    hub.hello();
    OBDUCK_CHECK(hub.send(stop).record == first.record);
    OBDUCK_CHECK(hub.publisher.streaming());
}

OBDUCK_TEST(a_retry_the_cache_no_longer_holds_runs_again_and_changes_nothing) {
    // D-064: the cache is best effort; the domain's idempotence is what prevents a second
    // effect. Sixteen later commands push the stop out of the cache.
    HubBoot hub(BOOT_1);
    OBDUCK_CHECK(hub.ready);
    hub.run_until(100);
    const CommandRequest stop = set_streaming(false, 0x240);
    OBDUCK_CHECK_EQ(status_of(hub.send(stop)), OK);
    hub.run_until(200);
    for (uint32_t index = 0; index < boot_identity::RESULT_CACHE_ENTRIES; index = index + 1) {
        CommandRequest select = command(CommandKind::SELECT_TELEMETRY_PLAN, 0x241 + index);
        select.plan_id = hub.layout.topic_id;
        OBDUCK_CHECK_EQ(status_of(hub.send(select)), OK);
    }
    // The boot beacon and the stop's have gone out; a second stop must add none.
    const std::size_t beacons = hub.listener.status_beacons.size();
    OBDUCK_CHECK_EQ(beacons, std::size_t{2});
    const Answer again = hub.send(stop);
    OBDUCK_CHECK_EQ(status_of(again), OK);
    OBDUCK_CHECK_EQ(again.response.result.state_revision, 1u);
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 1u);
    OBDUCK_CHECK(!hub.publisher.streaming());
    hub.run_until(300);
    OBDUCK_CHECK_EQ(hub.listener.status_beacons.size(), beacons);
}

OBDUCK_TEST(select_telemetry_plan_knows_only_the_dictionarys_topic) {
    HubBoot hub(BOOT_1);
    OBDUCK_CHECK(hub.ready);
    OBDUCK_CHECK_EQ(hub.layout.topic_id, uint8_t{1});
    CommandRequest select = command(CommandKind::SELECT_TELEMETRY_PLAN, 0x250);
    select.plan_id = 1;
    Answer answer = hub.send(select);
    OBDUCK_CHECK_EQ(status_of(answer), OK);
    OBDUCK_CHECK_EQ(answer.response.result.state_revision, 0u);

    select = command(CommandKind::SELECT_TELEMETRY_PLAN, 0x251);
    select.plan_id = 2;
    answer = hub.send(select);
    OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::NOT_FOUND));
    OBDUCK_CHECK(answer.response.result.human_detail.equals("PLAN_NOT_FOUND"));
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 0u);
}

OBDUCK_TEST(the_log_commands_are_unsupported_until_the_hub_has_log_storage) {
    // D-093 and D-095: no state makes StopLog wrong (D-064), so the answer is the build's,
    // UNSUPPORTED, as GetLogStatus already answers on the radio (D-083).
    HubBoot hub(BOOT_1);
    OBDUCK_CHECK(hub.ready);
    const CommandKind kinds[] = {CommandKind::START_LOG, CommandKind::STOP_LOG,
                                 CommandKind::ADD_LOG_MARKER, CommandKind::GET_LOG_STATUS};
    uint32_t request_id = 0x260;
    for (const CommandKind kind : kinds) {
        const Answer answer = hub.send(command(kind, request_id));
        request_id = request_id + 1;
        OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::UNSUPPORTED));
        OBDUCK_CHECK_EQ(answer.response.result.detail_code,
                        static_cast<uint32_t>(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
        OBDUCK_CHECK_EQ(answer.response.status.detail_code,
                        static_cast<uint32_t>(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
        OBDUCK_CHECK(answer.response.result.human_detail.equals("NO_LOG_STORAGE"));
    }
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 0u);
    OBDUCK_CHECK(!hub.send(command(CommandKind::GET_STATUS, 0x270)).response.report.logging);
}

OBDUCK_TEST(an_authenticated_gauge_is_refused_every_mutation_and_nothing_changes) {
    // Invariant 6 and step 7's exit, with an otherwise valid current nonce and request ID.
    HubBoot hub(BOOT_1);
    OBDUCK_CHECK(hub.ready);
    hub.run_until(200);
    const std::size_t beacons = hub.listener.status_beacons.size();
    const CommandKind kinds[] = {CommandKind::SET_STREAMING, CommandKind::SELECT_TELEMETRY_PLAN,
                                 CommandKind::START_LOG, CommandKind::STOP_LOG,
                                 CommandKind::ADD_LOG_MARKER};
    uint32_t request_id = 0x280;
    for (const CommandKind kind : kinds) {
        CommandRequest request = command(kind, request_id);
        request_id = request_id + 1;
        request.enabled = false;
        const Answer answer = hub.send(request, usb_protocol::PeerRole::GAUGE);
        OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::PERMISSION_DENIED));
        OBDUCK_CHECK_EQ(answer.response.status.detail_code,
                        static_cast<uint32_t>(DetailCode::GAUGE_MAY_NOT_MUTATE));
    }
    const std::size_t frames = hub.listener.frames;
    hub.run_until(1000);
    OBDUCK_CHECK(hub.listener.frames > frames);
    OBDUCK_CHECK(hub.publisher.streaming());
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 0u);
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), std::size_t{0});
    // Only the periodic beacon: nothing changed to announce.
    OBDUCK_CHECK(hub.listener.status_beacons.size() <= beacons + 1);
}

OBDUCK_TEST(a_reboot_streams_again_and_refuses_the_command_captured_before_it) {
    // Step 7's exit and D-049: SetStreaming is for the current boot only.
    const CommandRequest captured = set_streaming(false, 0x290);
    {
        HubBoot first(BOOT_1);
        OBDUCK_CHECK(first.ready);
        OBDUCK_CHECK_EQ(status_of(first.send(captured)), OK);
        OBDUCK_CHECK(!first.publisher.streaming());
    }

    HubBoot second(BOOT_2);
    OBDUCK_CHECK(second.ready);
    second.run_until(500);
    OBDUCK_CHECK(second.publisher.streaming());
    OBDUCK_CHECK(second.listener.frames > 0);

    const Answer refused = second.send(captured);
    OBDUCK_CHECK_EQ(status_of(refused), WRONG_STATE);
    const std::size_t frames = second.listener.frames;
    second.run_until(1000);
    OBDUCK_CHECK(second.listener.frames > frames);
    const Answer status = second.send(command(CommandKind::GET_STATUS, 0x291, ZERO_NONCE));
    OBDUCK_CHECK(status.response.report.streaming);
    OBDUCK_CHECK(!status.response.report.logging);
    OBDUCK_CHECK(status.response.report.boot_nonce.equals(second.config.device.boot_nonce));
}

OBDUCK_TEST(a_hub_whose_radio_never_started_takes_the_desired_state_and_reports_the_truth) {
    // D-049: a fault may keep RT stopped and is reported in status. Asking for RT does not
    // pretend it is running.
    HubBoot hub(BOOT_1, false);
    Answer answer = hub.send(set_streaming(true, 0x2a0));
    OBDUCK_CHECK_EQ(status_of(answer), OK);
    OBDUCK_CHECK_EQ(answer.response.result.state_revision, 0u);
    OBDUCK_CHECK(!hub.send(command(CommandKind::GET_STATUS, 0x2a1)).response.report.streaming);

    answer = hub.send(set_streaming(false, 0x2a2));
    OBDUCK_CHECK_EQ(status_of(answer), OK);
    OBDUCK_CHECK_EQ(answer.response.result.state_revision, 1u);
    OBDUCK_CHECK(!hub.publisher.streaming_requested());
    OBDUCK_CHECK(!hub.publisher.streaming());
}
