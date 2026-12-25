// ExecuteCommand through the dispatcher (MVP-PLAN.md step 7, D-082).
//
// Every test drives the real dispatcher with a real boot_identity::CommandTarget, record by
// record through the framing, and a recording executor that stands in for the Hub's domain.
// What is under test is the protocol's half: who may ask, what is checked in which order, which
// cache answers a retry, and what a retry is answered with. hub_runtime's hub_commands_test runs
// the same path against the Hub's real publisher.

#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"

#include "obduck/boot_identity/boot_identity.hpp"

#include "usb_test_support.hpp"

#include "obduck_test.hpp"

#include <array>
#include <memory>
#include <string>
#include <vector>

using namespace obduck::usb_protocol;  // NOLINT: a test of one component's whole surface

using obduck::boot_identity::CommandTarget;
using obduck::usb_protocol::test_support::feed_stream;

namespace {

constexpr uint32_t PROJECT_REVISION = 3;

std::array<uint8_t, 16> bytes16(uint8_t seed) {
    std::array<uint8_t, 16> bytes = {};
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<uint8_t>(seed + index);
    }
    return bytes;
}

const std::array<uint8_t, 16> CONSOLE_ID = bytes16(0xc0);
const std::array<uint8_t, 16> OTHER_CONSOLE_ID = bytes16(0x60);
const std::array<uint8_t, 16> BOOT_1 = bytes16(0xb1);
const std::array<uint8_t, 16> BOOT_2 = bytes16(0x52);
const std::array<uint8_t, 16> ZERO_NONCE = {};

// Records every call, and answers what the test tells it to.
class RecordingExecutor : public CommandExecutor {
public:
    CommandOutcome execute(const CommandRequest& command, uint32_t state_revision) override {
        calls.push_back(command.kind);
        revisions_offered.push_back(state_revision);
        return next;
    }

    CommandOutcome next;
    std::vector<CommandKind> calls;
    std::vector<uint32_t> revisions_offered;
};

class FixedStatus : public StatusSource {
public:
    LiveStatus live_status() const override {
        LiveStatus live;
        live.streaming = streaming;
        live.uptime_us = 4242;
        return live;
    }
    bool streaming = true;
};

struct Exchange {
    bool has_record = false;
    std::vector<uint8_t> record;   // the reply exactly as it would leave on the wire
    uint16_t message_type = 0;
    uint32_t request_id = 0;
    // Every response's field 1, whatever the message.
    ResponseStatus preamble;
    ExecuteCommandResponse response;
    bool decoded = false;
};

Exchange exchange(Dispatcher& dispatcher, uint16_t message_type, uint32_t request_id,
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
    ReceiveOutcome final_outcome;
    for (const uint8_t byte : wire) {
        const ReceiveOutcome outcome = receiver.push(byte);
        if (outcome.status != ReceiveStatus::NEED_MORE) {
            final_outcome = outcome;
        }
    }
    PeerContext peer;
    peer.role = role;
    peer.transport_authenticated = true;
    const Dispatcher::Reply reply = dispatcher.handle(final_outcome, peer);

    Exchange result;
    if (!reply.has_record) {
        return result;
    }
    result.has_record = true;
    result.record.assign(reply.record, reply.record + reply.record_length);
    RecordReceiver reply_receiver;
    const auto fed = feed_stream(reply_receiver, result.record);
    if (fed.records.size() != 1) {
        return result;
    }
    const ValidationResult& validation = fed.outcomes.at(0).validation;
    result.message_type = validation.header.message_type;
    result.request_id = validation.header.request_id;
    decode_response_preamble(validation.payload, validation.payload_length, result.preamble);
    result.decoded = decode_execute_command_response(validation.payload, validation.payload_length,
                                                     result.response);
    return result;
}

CommandRequest command(CommandKind kind, uint32_t request_id,
                       const std::array<uint8_t, 16>& nonce = BOOT_1,
                       const std::array<uint8_t, 16>& sender = CONSOLE_ID) {
    CommandRequest request;
    request.sender_id.assign(sender.data(), sender.size());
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

std::vector<uint8_t> encoded(const CommandRequest& request) {
    uint8_t buffer[MAX_COMMAND_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    if (!encode_command_request(request, buffer, sizeof(buffer), length)) {
        return {};
    }
    return std::vector<uint8_t>(buffer, buffer + length);
}

// A Hub with a Console that has finished Hello, a booted command target and an executor.
struct Hub {
    CommandTarget target;
    RecordingExecutor executor;
    FixedStatus status;
    DispatcherConfig config;
    std::unique_ptr<Dispatcher> dispatcher;

    explicit Hub(bool with_commands = true) {
        target.begin_boot(BOOT_1);
        config.origin = TransportOrigin::LOCAL_USB;
        config.device.kind = DEVICE_ROLE_HUB;
        config.device.project_revision = PROJECT_REVISION;
        const std::array<uint8_t, 16> project = bytes16(0xa0);
        config.device.project_id.assign(project.data(), project.size());
        const std::array<uint8_t, 16> hub = bytes16(0x10);
        config.device.device_id.assign(hub.data(), hub.size());
        config.device.boot_nonce.assign(BOOT_1.data(), BOOT_1.size());
        config.status_source = &status;
        if (with_commands) {
            config.command_target = &target;
            config.command_executor = &executor;
        }
        dispatcher.reset(new Dispatcher(config));
        hello();
    }

    void hello() {
        HelloRequest request;
        request.console_protocol_major = PROTOCOL_MAJOR;
        uint8_t buffer[MAX_HELLO_REQUEST_ENCODED] = {};
        std::size_t length = 0;
        encode_hello_request(request, buffer, sizeof(buffer), length);
        exchange(*dispatcher, static_cast<uint16_t>(MessageType::HELLO), 0x7001,
                 std::vector<uint8_t>(buffer, buffer + length));
    }

    Exchange send(const CommandRequest& request, PeerRole role = PeerRole::CONSOLE) {
        return exchange(*dispatcher, static_cast<uint16_t>(MessageType::EXECUTE_COMMAND),
                        request.request_id, encoded(request), role);
    }
};

uint32_t status_of(const Exchange& answer) {
    return answer.response.status.status;
}

constexpr uint32_t OK = static_cast<uint32_t>(StatusCode::OK);
constexpr uint32_t WRONG_STATE = static_cast<uint32_t>(StatusCode::WRONG_STATE);

}  // namespace

// --- the payloads ----------------------------------------------------------------------------

OBDUCK_TEST(a_command_request_round_trips_every_command) {
    const CommandKind kinds[] = {CommandKind::GET_STATUS,     CommandKind::SET_STREAMING,
                                 CommandKind::SELECT_TELEMETRY_PLAN, CommandKind::START_LOG,
                                 CommandKind::STOP_LOG,       CommandKind::ADD_LOG_MARKER,
                                 CommandKind::GET_LOG_STATUS};
    for (const CommandKind kind : kinds) {
        CommandRequest written = command(kind, 0x1234);
        written.enabled = kind == CommandKind::SET_STREAMING;
        written.plan_id = kind == CommandKind::SELECT_TELEMETRY_PLAN || kind == CommandKind::START_LOG ? 7 : 0;
        if (kind == CommandKind::START_LOG) {
            written.label.assign("bench run");
        }
        written.marker_kind = kind == CommandKind::ADD_LOG_MARKER ? 2 : 0;
        const std::vector<uint8_t> bytes = encoded(written);
        OBDUCK_CHECK(!bytes.empty());
        CommandRequest read;
        OBDUCK_CHECK(decode_command_request(bytes.data(), bytes.size(), read));
        OBDUCK_CHECK(read.kind == kind);
        OBDUCK_CHECK(read.sender_id.equals(written.sender_id));
        OBDUCK_CHECK(read.boot_nonce.equals(written.boot_nonce));
        OBDUCK_CHECK_EQ(read.request_id, 0x1234u);
        OBDUCK_CHECK_EQ(read.project_revision, PROJECT_REVISION);
        OBDUCK_CHECK_EQ(read.enabled, written.enabled);
        OBDUCK_CHECK_EQ(read.plan_id, written.plan_id);
        OBDUCK_CHECK(read.label.equals(kind == CommandKind::START_LOG ? "bench run" : ""));
        OBDUCK_CHECK_EQ(read.marker_kind, written.marker_kind);
    }
}

OBDUCK_TEST(a_command_number_this_build_does_not_know_decodes_as_no_command) {
    // A newer sender's command 17: protobuf skips the unknown field, and what is left must read
    // as "no command", never as the last one this build knows or as success.
    std::vector<uint8_t> bytes = encoded(command(CommandKind::NONE, 9));
    // Field 17, length-delimited, empty. The key (17 << 3) | 2 = 138 is a two-byte varint.
    bytes.push_back(0x8a);
    bytes.push_back(0x01);
    bytes.push_back(0x00);
    CommandRequest read;
    OBDUCK_CHECK(decode_command_request(bytes.data(), bytes.size(), read));
    OBDUCK_CHECK(read.kind == CommandKind::NONE);
}

OBDUCK_TEST(a_label_over_its_bound_is_refused_not_shortened) {
    std::vector<uint8_t> bytes = encoded(command(CommandKind::NONE, 9));
    // StartLog { label: 33 characters }, field 13 of CommandRequest.
    std::vector<uint8_t> start_log = {(2 << 3) | 2, 33};
    start_log.insert(start_log.end(), 33, 'x');
    bytes.push_back((13 << 3) | 2);
    bytes.push_back(static_cast<uint8_t>(start_log.size()));
    bytes.insert(bytes.end(), start_log.begin(), start_log.end());
    CommandRequest read;
    OBDUCK_CHECK(!decode_command_request(bytes.data(), bytes.size(), read));
}

// --- who may ask -----------------------------------------------------------------------------

OBDUCK_TEST(a_build_without_command_handling_still_answers_not_implemented) {
    Hub hub(false);
    const Exchange answer = hub.send(set_streaming(false, 0x100));
    OBDUCK_CHECK(answer.has_record);
    OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::UNSUPPORTED));
    OBDUCK_CHECK_EQ(answer.response.status.detail_code,
                    static_cast<uint32_t>(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
}

OBDUCK_TEST(a_gauge_is_refused_with_a_valid_nonce_and_request_and_nothing_is_recorded) {
    // D-048 and step 7's exit: even a well-formed command with the current nonce.
    Hub hub;
    const Exchange answer = hub.send(set_streaming(false, 0x101), PeerRole::GAUGE);
    OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::PERMISSION_DENIED));
    OBDUCK_CHECK_EQ(answer.response.status.detail_code,
                    static_cast<uint32_t>(DetailCode::GAUGE_MAY_NOT_MUTATE));
    OBDUCK_CHECK(hub.executor.calls.empty());
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), std::size_t{0});
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 0u);
}

OBDUCK_TEST(a_radio_facing_dispatcher_refuses_execute_command_before_anything_else) {
    Hub hub;
    hub.config.origin = TransportOrigin::RADIO;
    Dispatcher radio(hub.config);
    const CommandRequest request = set_streaming(false, 0x102);
    const Exchange answer = exchange(radio, static_cast<uint16_t>(MessageType::EXECUTE_COMMAND),
                                     request.request_id, encoded(request));
    OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::PERMISSION_DENIED));
    OBDUCK_CHECK_EQ(answer.response.status.detail_code,
                    static_cast<uint32_t>(DetailCode::LOCAL_USB_ONLY));
    OBDUCK_CHECK(hub.executor.calls.empty());
}

OBDUCK_TEST(a_console_that_has_not_said_hello_is_refused) {
    Hub hub;
    hub.dispatcher->connection_reset();
    const Exchange answer = hub.send(set_streaming(false, 0x103));
    OBDUCK_CHECK_EQ(status_of(answer), WRONG_STATE);
    OBDUCK_CHECK_EQ(answer.response.status.detail_code,
                    static_cast<uint32_t>(DetailCode::HELLO_REQUIRED));
    OBDUCK_CHECK(hub.executor.calls.empty());
}

// --- what a request must carry ---------------------------------------------------------------

OBDUCK_TEST(a_payload_that_does_not_decode_is_malformed) {
    Hub hub;
    const std::vector<uint8_t> garbage = {0x0a, 0x7f, 0x01};
    const Exchange answer = exchange(*hub.dispatcher, static_cast<uint16_t>(MessageType::EXECUTE_COMMAND),
                                     0x104, garbage);
    OBDUCK_CHECK(answer.decoded);
    OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(answer.response.status.detail_code,
                    static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    OBDUCK_CHECK(hub.executor.calls.empty());
}

OBDUCK_TEST(a_command_request_id_that_is_not_the_headers_is_malformed) {
    // docs/17: one operation, one idempotency identity.
    Hub hub;
    const CommandRequest request = set_streaming(false, 0x105);
    const Exchange answer = exchange(*hub.dispatcher, static_cast<uint16_t>(MessageType::EXECUTE_COMMAND),
                                     0x106, encoded(request));
    OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(answer.response.status.detail_code,
                    static_cast<uint32_t>(DetailCode::MALFORMED_PAYLOAD));
    OBDUCK_CHECK_EQ(answer.response.result.request_id, 0x106u);
    OBDUCK_CHECK(hub.executor.calls.empty());
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), std::size_t{0});
}

OBDUCK_TEST(no_command_is_refused_not_taken_for_a_no_op) {
    Hub hub;
    const Exchange answer = hub.send(command(CommandKind::NONE, 0x107));
    OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::UNSUPPORTED));
    OBDUCK_CHECK_EQ(answer.response.status.detail_code,
                    static_cast<uint32_t>(DetailCode::UNKNOWN_MESSAGE_TYPE));
    OBDUCK_CHECK(hub.executor.calls.empty());
}

OBDUCK_TEST(a_sender_or_nonce_that_is_not_sixteen_bytes_is_refused_never_padded) {
    Hub hub;
    // A short nonce padded into a zeroed array would be the GetStatus wildcard.
    CommandRequest short_nonce = command(CommandKind::GET_STATUS, 0x108);
    short_nonce.boot_nonce.assign(BOOT_1.data(), 15);
    Exchange answer = hub.send(short_nonce);
    OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(answer.response.status.detail_code,
                    static_cast<uint32_t>(DetailCode::INVALID_IDENTIFIER));

    CommandRequest no_sender = set_streaming(false, 0x109);
    no_sender.sender_id = DeviceId();
    answer = hub.send(no_sender);
    OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(answer.response.status.detail_code,
                    static_cast<uint32_t>(DetailCode::INVALID_IDENTIFIER));
    OBDUCK_CHECK(hub.executor.calls.empty());
}

// --- the boot nonce --------------------------------------------------------------------------

OBDUCK_TEST(get_status_with_the_zero_nonce_returns_the_current_nonce_and_is_never_recorded) {
    Hub hub;
    hub.status.streaming = false;
    const Exchange answer = hub.send(command(CommandKind::GET_STATUS, 0x110, ZERO_NONCE));
    OBDUCK_CHECK(answer.decoded);
    OBDUCK_CHECK_EQ(status_of(answer), OK);
    OBDUCK_CHECK(answer.response.has_result);
    OBDUCK_CHECK_EQ(answer.response.result.request_id, 0x110u);
    OBDUCK_CHECK(answer.response.has_report);
    OBDUCK_CHECK(answer.response.report.boot_nonce.equals(hub.config.device.boot_nonce));
    OBDUCK_CHECK_EQ(answer.response.report.project_revision, PROJECT_REVISION);
    OBDUCK_CHECK(!answer.response.report.streaming);
    OBDUCK_CHECK_EQ(answer.response.report.uptime_us, uint64_t{4242});
    OBDUCK_CHECK(hub.executor.calls.empty());
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), std::size_t{0});

    // With the current nonce too; with another boot's, refused.
    OBDUCK_CHECK_EQ(status_of(hub.send(command(CommandKind::GET_STATUS, 0x111))), OK);
    OBDUCK_CHECK_EQ(status_of(hub.send(command(CommandKind::GET_STATUS, 0x112, BOOT_2))), WRONG_STATE);
}

OBDUCK_TEST(a_mutation_with_the_zero_nonce_is_refused_before_anything_runs) {
    Hub hub;
    const Exchange answer = hub.send(set_streaming(false, 0x113, ZERO_NONCE));
    OBDUCK_CHECK_EQ(status_of(answer), WRONG_STATE);
    OBDUCK_CHECK_EQ(answer.response.status.detail_code, static_cast<uint32_t>(DetailCode::NONE));
    OBDUCK_CHECK(hub.executor.calls.empty());
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), std::size_t{0});
}

OBDUCK_TEST(a_stale_nonce_is_refused_before_the_result_cache_is_consulted) {
    // The current boot ran request 0x114. The same request under another boot's nonce must be
    // refused on the nonce: not answered from the cache, and not REQUEST_ID_CONFLICT, which is
    // what a lookup before the nonce check would say.
    Hub hub;
    OBDUCK_CHECK_EQ(status_of(hub.send(set_streaming(false, 0x114))), OK);
    const Exchange answer = hub.send(set_streaming(false, 0x114, BOOT_2));
    OBDUCK_CHECK_EQ(status_of(answer), WRONG_STATE);
    OBDUCK_CHECK_EQ(answer.response.status.detail_code, static_cast<uint32_t>(DetailCode::NONE));
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), std::size_t{1});
}

OBDUCK_TEST(a_command_captured_before_the_hub_rebooted_is_refused_on_its_nonce) {
    Hub hub;
    const CommandRequest captured = set_streaming(false, 0x115);
    OBDUCK_CHECK_EQ(status_of(hub.send(captured)), OK);

    // The Hub reboots: a new boot nonce, an empty cache, a new connection.
    hub.target.begin_boot(BOOT_2);
    hub.config.device.boot_nonce.assign(BOOT_2.data(), BOOT_2.size());
    hub.dispatcher.reset(new Dispatcher(hub.config));
    hub.hello();

    const Exchange answer = hub.send(captured);
    OBDUCK_CHECK_EQ(status_of(answer), WRONG_STATE);
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), std::size_t{1});
    // The same command under the new nonce runs.
    OBDUCK_CHECK_EQ(status_of(hub.send(set_streaming(false, 0x116, BOOT_2))), OK);
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), std::size_t{2});
}

OBDUCK_TEST(a_target_with_no_boot_identity_runs_nothing_not_even_get_status) {
    Hub hub;
    hub.target.report_random_fault();
    Exchange answer = hub.send(set_streaming(false, 0x117));
    OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
    answer = hub.send(command(CommandKind::GET_STATUS, 0x118, ZERO_NONCE));
    OBDUCK_CHECK_EQ(status_of(answer), static_cast<uint32_t>(StatusCode::INTERNAL_ERROR));
    OBDUCK_CHECK(!answer.response.has_report);
    OBDUCK_CHECK(hub.executor.calls.empty());
}

// --- the project revision --------------------------------------------------------------------

OBDUCK_TEST(a_mutation_composed_against_another_revision_changes_nothing) {
    Hub hub;
    CommandRequest request = set_streaming(false, 0x119);
    request.project_revision = PROJECT_REVISION + 1;
    const Exchange answer = hub.send(request);
    OBDUCK_CHECK_EQ(status_of(answer), WRONG_STATE);
    OBDUCK_CHECK_EQ(answer.response.status.detail_code, static_cast<uint32_t>(DetailCode::NONE));
    OBDUCK_CHECK(answer.response.status.human_detail.equals("PROJECT_REVISION"));
    OBDUCK_CHECK_EQ(answer.response.result.state_revision, 0u);
    OBDUCK_CHECK(hub.executor.calls.empty());
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 0u);
    // Nothing includes the result cache: only a command that ran is recorded (D-083), so the
    // same request ID composed against the active revision runs rather than conflicting.
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), std::size_t{0});
    hub.executor.next.changed = true;
    const Exchange corrected = hub.send(set_streaming(false, 0x119));
    OBDUCK_CHECK_EQ(status_of(corrected), OK);
    OBDUCK_CHECK_EQ(corrected.response.result.state_revision, 1u);
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), std::size_t{1});

    // GetStatus is the bootstrap: a Console that does not know the revision yet may ask.
    CommandRequest status = command(CommandKind::GET_STATUS, 0x11a, ZERO_NONCE);
    status.project_revision = 0;
    OBDUCK_CHECK_EQ(status_of(hub.send(status)), OK);
}

// --- a configuration fault ---------------------------------------------------------------------

OBDUCK_TEST(a_hub_whose_configuration_faulted_at_boot_refuses_every_mutation_but_answers_status) {
    // D-087: the stored configuration failed validation, so nothing runs. It keeps the
    // project's revision, so a command composed against it passes step 5 and must still be
    // refused, unrecorded, before the executor sees it.
    Hub hub;
    hub.config.device.configuration_fault = true;
    hub.dispatcher.reset(new Dispatcher(hub.config));
    hub.hello();

    const Exchange answer = hub.send(set_streaming(true, 0x160));
    OBDUCK_CHECK_EQ(status_of(answer), WRONG_STATE);
    OBDUCK_CHECK(answer.response.status.human_detail.equals("CONFIGURATION_FAULT"));
    OBDUCK_CHECK(hub.executor.calls.empty());
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), std::size_t{0});
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 0u);

    const Exchange status = hub.send(command(CommandKind::GET_STATUS, 0x161, ZERO_NONCE));
    OBDUCK_CHECK_EQ(status_of(status), OK);
    OBDUCK_CHECK(status.response.has_report);
    OBDUCK_CHECK(status.response.report.configuration_fault);
}

// --- execution, the state revision and the one cache -----------------------------------------

OBDUCK_TEST(a_change_advances_the_state_revision_and_a_no_change_does_not) {
    Hub hub;
    hub.executor.next.changed = true;
    Exchange answer = hub.send(set_streaming(false, 0x120));
    OBDUCK_CHECK_EQ(status_of(answer), OK);
    OBDUCK_CHECK_EQ(answer.response.result.state_revision, 1u);
    OBDUCK_CHECK_EQ(hub.executor.revisions_offered.back(), 1u);
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 1u);

    hub.executor.next.changed = false;
    answer = hub.send(set_streaming(false, 0x121));
    OBDUCK_CHECK_EQ(answer.response.result.state_revision, 1u);
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 1u);
    // GetStatus reports the same revision.
    answer = hub.send(command(CommandKind::GET_STATUS, 0x122));
    OBDUCK_CHECK_EQ(answer.response.report.state_revision, 1u);
}

OBDUCK_TEST(a_retry_returns_the_recorded_result_byte_for_byte_without_running_again) {
    Hub hub;
    hub.executor.next.changed = true;
    const CommandRequest request = set_streaming(false, 0x130);
    const Exchange first = hub.send(request);
    OBDUCK_CHECK_EQ(status_of(first), OK);
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), std::size_t{1});

    // Whatever the executor would say now, the retry is answered from the record.
    hub.executor.next.status = StatusCode::INTERNAL_ERROR;
    const Exchange retry = hub.send(request);
    OBDUCK_CHECK(retry.record == first.record);
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), std::size_t{1});
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 1u);
}

OBDUCK_TEST(a_refusal_is_recorded_too_and_replayed_with_its_reason) {
    // The executor's refusal: the command ran, and step 6 records what it answered. A refusal at
    // steps 1 to 5, before anything ran, is not recorded (D-083).
    Hub hub;
    // A change first, so the Hub has a revision a refusal could wrongly report.
    hub.executor.next.changed = true;
    OBDUCK_CHECK_EQ(hub.send(set_streaming(false, 0x12f)).response.result.state_revision, 1u);

    hub.executor.next = CommandOutcome();
    hub.executor.next.status = StatusCode::NOT_FOUND;
    hub.executor.next.reason = "PLAN_NOT_FOUND";
    CommandRequest request = command(CommandKind::SELECT_TELEMETRY_PLAN, 0x131);
    request.plan_id = 9;
    const Exchange first = hub.send(request);
    OBDUCK_CHECK_EQ(status_of(first), static_cast<uint32_t>(StatusCode::NOT_FOUND));
    OBDUCK_CHECK(first.response.status.human_detail.equals("PLAN_NOT_FOUND"));
    OBDUCK_CHECK(first.response.result.human_detail.equals("PLAN_NOT_FOUND"));
    // A refusal reports no state.
    OBDUCK_CHECK_EQ(first.response.result.state_revision, 0u);

    hub.executor.next = CommandOutcome();
    const Exchange retry = hub.send(request);
    OBDUCK_CHECK(retry.record == first.record);
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), std::size_t{2});
}

OBDUCK_TEST(a_retry_after_the_usb_connection_dropped_is_still_answered_from_the_record) {
    // Step 7's exit: "including after a USB reconnect during the same Hub boot". The
    // dispatcher's own cache ends with the connection; the boot-scoped one does not (D-082).
    Hub hub;
    hub.executor.next.changed = true;
    const CommandRequest request = set_streaming(false, 0x132);
    const Exchange first = hub.send(request);
    hub.dispatcher->connection_reset();
    hub.hello();
    const Exchange retry = hub.send(request);
    OBDUCK_CHECK(retry.record == first.record);
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), std::size_t{1});
}

OBDUCK_TEST(a_reused_request_id_with_another_payload_is_a_conflict_and_changes_nothing) {
    Hub hub;
    hub.executor.next.changed = true;
    const Exchange first = hub.send(set_streaming(false, 0x133));
    const Exchange conflict = hub.send(set_streaming(true, 0x133));
    OBDUCK_CHECK_EQ(status_of(conflict), static_cast<uint32_t>(StatusCode::REQUEST_ID_CONFLICT));
    OBDUCK_CHECK_EQ(conflict.response.result.request_id, 0x133u);
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), std::size_t{1});
    OBDUCK_CHECK_EQ(hub.dispatcher->device().state_revision, 1u);
    // The conflict did not overwrite the record: the original still replays.
    const Exchange retry = hub.send(set_streaming(false, 0x133));
    OBDUCK_CHECK(retry.record == first.record);
}

OBDUCK_TEST(the_cache_is_keyed_by_sender_too) {
    Hub hub;
    hub.send(set_streaming(false, 0x134));
    CommandRequest other = set_streaming(false, 0x134);
    other.sender_id.assign(OTHER_CONSOLE_ID.data(), OTHER_CONSOLE_ID.size());
    OBDUCK_CHECK_EQ(status_of(hub.send(other)), OK);
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), std::size_t{2});
}

OBDUCK_TEST(an_evicted_record_executes_again_as_d064_allows) {
    // The cache is best effort (D-064). Sixteen later commands push the first one out, and its
    // retry runs again; the domain's idempotence, not the cache, is what makes that harmless.
    Hub hub;
    const CommandRequest first = set_streaming(false, 0x140);
    hub.send(first);
    for (uint32_t index = 0; index < obduck::boot_identity::RESULT_CACHE_ENTRIES; index = index + 1) {
        hub.send(set_streaming(false, 0x141 + index));
    }
    const std::size_t before = hub.executor.calls.size();
    hub.send(first);
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), before + 1);
}

OBDUCK_TEST(get_log_status_needs_the_current_nonce_and_is_not_recorded) {
    Hub hub;
    hub.executor.next.status = StatusCode::WRONG_STATE;
    OBDUCK_CHECK_EQ(status_of(hub.send(command(CommandKind::GET_LOG_STATUS, 0x150, ZERO_NONCE))),
                    WRONG_STATE);
    OBDUCK_CHECK(hub.executor.calls.empty());
    hub.send(command(CommandKind::GET_LOG_STATUS, 0x151));
    OBDUCK_CHECK_EQ(hub.executor.calls.size(), std::size_t{1});
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), std::size_t{0});
}

OBDUCK_TEST(the_dispatchers_own_cache_never_answers_execute_command) {
    // D-082: one cache per request. An ExecuteCommand never takes a slot in the dispatcher's
    // per-connection cache, so a provisioning request under the same request ID is not a
    // conflict there, and the ExecuteCommand's retry is still answered from its own record.
    Hub hub;
    hub.executor.next.changed = true;
    const CommandRequest request = set_streaming(false, 0x160);
    const Exchange first = hub.send(request);
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), std::size_t{1});
    // A provisioning request under the same request ID is its own request, in its own cache.
    // It names a 16-byte transaction that is not staged, which is OK (D-090).
    AbortProvisionRequest abort;
    const uint8_t transaction[16] = {0x16, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                     0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f};
    abort.transaction_id.assign(transaction, sizeof(transaction));
    uint8_t abort_payload[64] = {};
    std::size_t abort_length = 0;
    OBDUCK_CHECK(encode_abort_provision_request(abort, abort_payload, sizeof(abort_payload),
                                                abort_length));
    const Exchange other = exchange(*hub.dispatcher,
                                    static_cast<uint16_t>(MessageType::ABORT_PROVISION), 0x160,
                                    std::vector<uint8_t>(abort_payload, abort_payload + abort_length));
    OBDUCK_CHECK(other.has_record);
    OBDUCK_CHECK_EQ(other.message_type, static_cast<uint16_t>(MessageType::ABORT_PROVISION));
    OBDUCK_CHECK_EQ(other.preamble.status, OK);
    const Exchange retry = hub.send(request);
    OBDUCK_CHECK(retry.record == first.record);
}
