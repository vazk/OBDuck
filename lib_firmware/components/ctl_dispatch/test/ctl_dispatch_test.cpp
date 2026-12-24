// The ctl dispatcher, every branch, driven through on_request() with the clock in the test's
// hand.
//
// Requests are built and answers are read here with nanopb directly, not with the component's
// own envelope helpers, so a fault shared by its encoder and its decoder cannot hide. The
// client's helpers have their own tests at the end.
//
// Device IDs and nonces here are arbitrary test values, not keys.

#include "obduck/ctl_dispatch/client.hpp"
#include "obduck/ctl_dispatch/dispatcher.hpp"
#include "obduck/ctl_dispatch/envelope.hpp"

#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include "control.pb.h"
#include "pb_common.h"
#include "pb_decode.h"
#include "pb_encode.h"
#include "usb.pb.h"

#include <array>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using obduck::boot_identity::BootNonce;
using obduck::boot_identity::CommandTarget;
using obduck::boot_identity::SenderId;
using obduck::boot_identity::ZERO_BOOT_NONCE;
using obduck::ctl_dispatch::AnswerStatus;
using obduck::ctl_dispatch::CommandAnswer;
using obduck::ctl_dispatch::CtlClient;
using obduck::ctl_dispatch::CtlDispatcher;
using obduck::ctl_dispatch::DetailCode;
using obduck::ctl_dispatch::DispatchCounters;
using obduck::ctl_dispatch::ECHO_BUCKET_TOKENS;
using obduck::ctl_dispatch::ECHO_REFILL_US;
using obduck::ctl_dispatch::StatusProvider;
using obduck::ctl_transport::CloseCode;
using obduck::ctl_transport::MAX_MESSAGE_BYTES;
using obduck::ctl_transport::Reply;
using obduck::ctl_transport::Request;
using obduck::radio_session::MAX_CTL_PEERS;
using obduck::radio_session::Peer;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

constexpr uint32_t COMMAND_REQUEST = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_REQUEST;
constexpr uint32_t COMMAND_RESULT = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_RESULT;
constexpr uint32_t STATUS_REPORT = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_STATUS_REPORT;
constexpr uint32_t ECHO_REQUEST = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_ECHO_REQUEST;
constexpr uint32_t ECHO_RESPONSE = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_ECHO_RESPONSE;

constexpr uint64_t MS = 1000;
constexpr uint32_t REQUEST_ID = 0x5eed1234;
constexpr uint8_t GAUGE_ADDRESS = 0x20;

const SenderId HUB_ID = {{0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c,
                          0x1d, 0x1e, 0x1f, 0x10}};
const SenderId GAUGE_ID = {{0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xcb,
                            0xcc, 0xcd, 0xce, 0xcf, 0xc0}};
const BootNonce BOOT_NONCE = {{0x5a, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a,
                               0x0b, 0x0c, 0x0d, 0x0e, 0x0f}};
const BootNonce OLD_BOOT_NONCE = {{0x6b, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
                                   0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f}};

// The commands that change Hub state, by oneof tag. Every one is refused over the radio.
const pb_size_t MUTATIONS[] = {obduck_ctl_CommandRequest_set_streaming_tag,
                               obduck_ctl_CommandRequest_select_telemetry_plan_tag,
                               obduck_ctl_CommandRequest_start_log_tag,
                               obduck_ctl_CommandRequest_stop_log_tag,
                               obduck_ctl_CommandRequest_add_log_marker_tag};

int code_of(CloseCode code) {
    return static_cast<int>(code);
}

uint32_t detail_of(DetailCode detail) {
    return static_cast<uint32_t>(detail);
}

Peer peer_with(uint8_t address, const SenderId& device_id) {
    Peer peer;
    peer.in_use = true;
    peer.logical_address = address;
    peer.device_id = device_id;
    return peer;
}

const Peer& gauge_peer() {
    static const Peer peer = peer_with(GAUGE_ADDRESS, GAUGE_ID);
    return peer;
}

std::vector<uint8_t> pattern(std::size_t length, uint8_t seed) {
    std::vector<uint8_t> bytes(length);
    for (std::size_t index = 0; index < length; ++index) {
        bytes[index] = static_cast<uint8_t>(seed + 37 * index + (index >> 7));
    }
    return bytes;
}

// --- Building requests with nanopb directly ---------------------------------------------------

template <typename Message>
std::vector<uint8_t> encode_message(const pb_msgdesc_t* fields, const Message& message) {
    std::vector<uint8_t> out(2048);
    pb_ostream_t stream = pb_ostream_from_buffer(out.data(), out.size());
    if (!pb_encode(&stream, fields, &message)) {
        std::abort();
    }
    out.resize(stream.bytes_written);
    return out;
}

std::vector<uint8_t> envelope(uint32_t msg_type, bool critical, const std::vector<uint8_t>& body) {
    static obduck_ctl_CtlEnvelope message;
    message = obduck_ctl_CtlEnvelope_init_zero;
    message.msg_type = msg_type;
    message.critical = critical;
    if (body.size() > sizeof(message.body.bytes)) {
        std::abort();
    }
    message.body.size = static_cast<pb_size_t>(body.size());
    if (!body.empty()) {
        std::memcpy(message.body.bytes, body.data(), body.size());
    }
    return encode_message(obduck_ctl_CtlEnvelope_fields, message);
}

std::vector<uint8_t> echo_envelope(uint32_t sequence, const std::vector<uint8_t>& payload,
                                   bool critical = false) {
    static obduck_ctl_EchoRequest echo;
    echo = obduck_ctl_EchoRequest_init_zero;
    echo.sequence = sequence;
    echo.payload.size = static_cast<pb_size_t>(payload.size());
    if (!payload.empty()) {
        std::memcpy(echo.payload.bytes, payload.data(), payload.size());
    }
    return envelope(ECHO_REQUEST, critical, encode_message(obduck_ctl_EchoRequest_fields, echo));
}

// A command with every field valid: the Gauge's own ID, a nonzero request ID, this boot's nonce.
obduck_ctl_CommandRequest command_with(pb_size_t tag) {
    obduck_ctl_CommandRequest command = obduck_ctl_CommandRequest_init_zero;
    command.sender_id.size = 16;
    std::memcpy(command.sender_id.bytes, GAUGE_ID.data(), 16);
    command.request_id = REQUEST_ID;
    command.boot_nonce.size = 16;
    std::memcpy(command.boot_nonce.bytes, BOOT_NONCE.data(), 16);
    command.which_command = tag;
    if (tag == obduck_ctl_CommandRequest_set_streaming_tag) {
        command.command.set_streaming.enabled = false;
    } else if (tag == obduck_ctl_CommandRequest_select_telemetry_plan_tag) {
        command.command.select_telemetry_plan.plan_id = 2;
    } else if (tag == obduck_ctl_CommandRequest_start_log_tag) {
        command.command.start_log.plan_id = 1;
    } else if (tag == obduck_ctl_CommandRequest_add_log_marker_tag) {
        command.command.add_log_marker.kind = obduck_ctl_LogMarkerKind_LOG_MARKER_KIND_GENERIC;
    }
    return command;
}

obduck_ctl_CommandRequest get_status_with(const BootNonce& nonce) {
    obduck_ctl_CommandRequest command = command_with(obduck_ctl_CommandRequest_get_status_tag);
    std::memcpy(command.boot_nonce.bytes, nonce.data(), 16);
    return command;
}

std::vector<uint8_t> command_envelope(const obduck_ctl_CommandRequest& command,
                                      bool critical = false) {
    return envelope(COMMAND_REQUEST, critical,
                    encode_message(obduck_ctl_CommandRequest_fields, command));
}

// --- Asking and reading the answer --------------------------------------------------------------

struct Answer {
    bool answered = false;
    bool refused = false;
    int code = -1;
    std::vector<uint8_t> bytes;

    bool closed_with(CloseCode expected) const {
        return answered && refused && code == code_of(expected);
    }

    bool responded() const {
        return answered && !refused;
    }
};

Answer ask(CtlDispatcher& dispatcher, const Peer* peer, const std::vector<uint8_t>& message,
           bool critical, uint64_t now_us) {
    static uint8_t buffer[MAX_MESSAGE_BYTES] = {};
    std::memset(buffer, 0, sizeof(buffer));
    Reply reply(buffer, sizeof(buffer));
    Request request;
    request.peer = peer;
    request.stream_id = 0x1234;
    request.critical = critical;
    request.message = message.data();
    request.length = message.size();
    request.now_us = now_us;
    dispatcher.on_request(request, reply);

    Answer answer;
    answer.answered = reply.answered();
    answer.refused = reply.refused();
    answer.code = code_of(reply.code());
    if (answer.responded()) {
        answer.bytes.assign(buffer, buffer + reply.length());
    }
    return answer;
}

Answer ask(CtlDispatcher& dispatcher, const std::vector<uint8_t>& message, bool critical = false,
           uint64_t now_us = 0) {
    return ask(dispatcher, &gauge_peer(), message, critical, now_us);
}

// An answer's envelope and the message it carries, decoded with nanopb directly.
struct Decoded {
    bool ok = false;
    uint32_t msg_type = 0;
    bool critical = false;
    obduck_ctl_EchoResponse echo = obduck_ctl_EchoResponse_init_zero;
    obduck_ctl_CommandResult result = obduck_ctl_CommandResult_init_zero;
    obduck_ctl_StatusReport report = obduck_ctl_StatusReport_init_zero;
};

Decoded decode_answer(const Answer& answer) {
    static obduck_ctl_CtlEnvelope message;
    Decoded decoded;
    message = obduck_ctl_CtlEnvelope_init_zero;
    pb_istream_t stream = pb_istream_from_buffer(answer.bytes.data(), answer.bytes.size());
    if (!answer.responded() || !pb_decode(&stream, obduck_ctl_CtlEnvelope_fields, &message)) {
        return decoded;
    }
    decoded.msg_type = message.msg_type;
    decoded.critical = message.critical;
    pb_istream_t body = pb_istream_from_buffer(message.body.bytes, message.body.size);
    if (message.msg_type == ECHO_RESPONSE) {
        decoded.ok = pb_decode(&body, obduck_ctl_EchoResponse_fields, &decoded.echo);
    } else if (message.msg_type == COMMAND_RESULT) {
        decoded.ok = pb_decode(&body, obduck_ctl_CommandResult_fields, &decoded.result);
    } else if (message.msg_type == STATUS_REPORT) {
        decoded.ok = pb_decode(&body, obduck_ctl_StatusReport_fields, &decoded.report);
    }
    return decoded;
}

bool is_result(const Answer& answer, obduck_ctl_StatusCode status, DetailCode detail,
               uint32_t request_id = REQUEST_ID) {
    const Decoded decoded = decode_answer(answer);
    return decoded.ok && decoded.msg_type == COMMAND_RESULT && !decoded.critical &&
           decoded.result.status == status && decoded.result.detail_code == detail_of(detail) &&
           decoded.result.request_id == request_id && decoded.result.state_revision == 0;
}

bool echoed(const Answer& answer, uint32_t sequence, const std::vector<uint8_t>& payload) {
    const Decoded decoded = decode_answer(answer);
    return decoded.ok && decoded.msg_type == ECHO_RESPONSE && !decoded.critical &&
           decoded.echo.sequence == sequence && decoded.echo.payload.size == payload.size() &&
           (payload.empty() ||
            std::memcmp(decoded.echo.payload.bytes, payload.data(), payload.size()) == 0);
}

// --- A Hub -------------------------------------------------------------------------------------

struct FakeHubState : public StatusProvider {
    void fill_status(obduck_ctl_StatusReport& report) override {
        fills = fills + 1;
        report.project_id.size = 16;
        std::memset(report.project_id.bytes, 0x9a, 16);
        report.hub_device_id.size = 16;
        std::memcpy(report.hub_device_id.bytes, HUB_ID.data(), 16);
        report.project_revision = 3;
        report.state_revision = state_revision;
        report.streaming = streaming;
        report.can_mode = obduck_ctl_CanMode_CAN_MODE_LISTEN_ONLY;
        std::strcpy(report.fw_version, "0.4.0-test");
        report.uptime_us = 123456789;
        // A provider that writes a nonce of its own is overruled by the CommandTarget's.
        report.boot_nonce.size = 16;
        std::memset(report.boot_nonce.bytes, 0xee, 16);
    }

    bool streaming = true;
    uint32_t state_revision = 7;
    int fills = 0;
};

struct Hub {
    Hub() {
        target.begin_boot(BOOT_NONCE);
    }

    CommandTarget target;
    FakeHubState state;
    CtlDispatcher dispatcher{target, state};
};

bool reports_this_boot(const Answer& answer) {
    const Decoded decoded = decode_answer(answer);
    return decoded.ok && decoded.msg_type == STATUS_REPORT && !decoded.critical &&
           decoded.report.boot_nonce.size == 16 &&
           std::memcmp(decoded.report.boot_nonce.bytes, BOOT_NONCE.data(), 16) == 0 &&
           decoded.report.hub_device_id.size == 16 &&
           std::memcmp(decoded.report.hub_device_id.bytes, HUB_ID.data(), 16) == 0 &&
           decoded.report.state_revision == 7 && decoded.report.streaming &&
           std::string(decoded.report.fw_version) == "0.4.0-test";
}

}  // namespace

// --- The registry this dispatcher answers in ---------------------------------------------------

OBDUCK_TEST(the_status_and_detail_codes_are_the_usb_registrys) {
    const JsonValue authority = load_vector("usb_authority_v1.json");
    const JsonValue& details = authority.at("detail_codes");
    OBDUCK_CHECK_EQ(details.at("NONE").as_uint64(), uint64_t{detail_of(DetailCode::NONE)});
    OBDUCK_CHECK_EQ(details.at("LOCAL_USB_ONLY").as_uint64(),
                    uint64_t{detail_of(DetailCode::LOCAL_USB_ONLY)});
    OBDUCK_CHECK_EQ(details.at("NOT_IMPLEMENTED_IN_THIS_BUILD").as_uint64(),
                    uint64_t{detail_of(DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD)});
    OBDUCK_CHECK_EQ(details.at("MALFORMED_PAYLOAD").as_uint64(),
                    uint64_t{detail_of(DetailCode::MALFORMED_PAYLOAD)});
    OBDUCK_CHECK_EQ(details.at("INVALID_IDENTIFIER").as_uint64(),
                    uint64_t{detail_of(DetailCode::INVALID_IDENTIFIER)});
    OBDUCK_CHECK_EQ(details.at("UNKNOWN_MESSAGE_TYPE").as_uint64(),
                    uint64_t{detail_of(DetailCode::UNKNOWN_MESSAGE_TYPE)});

    const JsonValue& statuses = authority.at("status_codes");
    OBDUCK_CHECK_EQ(statuses.size(), obduck::ctl_dispatch::STATUS_CODE_COUNT);
    const char* names[] = {"OK",          "INVALID_ARGUMENT",  "UNSUPPORTED",
                           "WRONG_STATE", "PERMISSION_DENIED", "BUSY",
                           "NOT_FOUND",   "INTEGRITY_FAILED",  "OUT_OF_SPACE",
                           "REQUEST_ID_CONFLICT", "UNSUPPORTED_MAJOR", "INTERNAL_ERROR"};
    for (uint64_t value = 0; value < obduck::ctl_dispatch::STATUS_CODE_COUNT; ++value) {
        OBDUCK_CHECK_EQ(statuses.at(names[value]).as_uint64(), value);
    }
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED),
                    statuses.at("PERMISSION_DENIED").as_uint64());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(obduck_ctl_StatusCode_STATUS_CODE_INTERNAL_ERROR),
                    statuses.at("INTERNAL_ERROR").as_uint64());
}

// --- The envelope and the critical rule --------------------------------------------------------

OBDUCK_TEST(an_envelope_that_does_not_decode_closes_malformed) {
    Hub hub;
    // A truncated varint, a length past the end, and a wrong wire type for msg_type.
    const std::vector<std::vector<uint8_t>> broken = {
        {0x08, 0xff},
        {0x08, 0x07, 0x1a, 0x05, 0x01},
        {0x0a, 0x01, 0x07},
    };
    for (const std::vector<uint8_t>& message : broken) {
        OBDUCK_CHECK(ask(hub.dispatcher, message).closed_with(CloseCode::MALFORMED));
    }
    // A body of 1035 bytes, all present, one over its bound.
    std::vector<uint8_t> oversized = {0x08, 0x07, 0x1a, 0x8b, 0x08};
    oversized.resize(oversized.size() + 1035, 0x00);
    OBDUCK_CHECK(ask(hub.dispatcher, oversized).closed_with(CloseCode::MALFORMED));
    OBDUCK_CHECK_EQ(hub.dispatcher.counters().malformed, 4u);
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
}

OBDUCK_TEST(a_critical_flag_that_disagrees_with_the_envelope_closes_malformed) {
    Hub hub;
    const std::vector<uint8_t> payload = pattern(8, 1);
    // The flag without the field, and the field without the flag, on a type the Hub handles,
    // on one it does not, and on a GetStatus that would otherwise be answered.
    OBDUCK_CHECK(ask(hub.dispatcher, echo_envelope(1, payload, false), true)
                     .closed_with(CloseCode::MALFORMED));
    OBDUCK_CHECK(ask(hub.dispatcher, echo_envelope(1, payload, true), false)
                     .closed_with(CloseCode::MALFORMED));
    OBDUCK_CHECK(ask(hub.dispatcher, envelope(99, false, {}), true)
                     .closed_with(CloseCode::MALFORMED));
    OBDUCK_CHECK(ask(hub.dispatcher, envelope(99, true, {}), false)
                     .closed_with(CloseCode::MALFORMED));
    const obduck_ctl_CommandRequest get_status = get_status_with(ZERO_BOOT_NONCE);
    OBDUCK_CHECK(ask(hub.dispatcher, command_envelope(get_status, false), true)
                     .closed_with(CloseCode::MALFORMED));
    OBDUCK_CHECK_EQ(hub.dispatcher.counters().critical_mismatches, 5u);
    // Nothing was acted on: no status read, and the echo bucket is still full.
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
    for (uint32_t index = 0; index < ECHO_BUCKET_TOKENS; ++index) {
        OBDUCK_CHECK(ask(hub.dispatcher, echo_envelope(index, payload)).responded());
    }
}

OBDUCK_TEST(a_type_no_device_handles_closes_unsupported_or_unsupported_critical) {
    Hub hub;
    // Unspecified, every response and every non-request type, and values past the registry.
    const uint32_t types[] = {0, 1, 2, 4, 5, 6, 8, 9, 200, 0xffffffffu};
    for (const uint32_t type : types) {
        OBDUCK_CHECK(ask(hub.dispatcher, envelope(type, false, pattern(4, 2)), false)
                         .closed_with(CloseCode::UNSUPPORTED));
        OBDUCK_CHECK(ask(hub.dispatcher, envelope(type, true, pattern(4, 2)), true)
                         .closed_with(CloseCode::UNSUPPORTED_CRITICAL));
    }
    OBDUCK_CHECK_EQ(hub.dispatcher.counters().unsupported, 10u);
    OBDUCK_CHECK_EQ(hub.dispatcher.counters().unsupported_critical, 10u);
    // An empty message is an envelope with every field at its default: msg_type 0.
    OBDUCK_CHECK(ask(hub.dispatcher, std::vector<uint8_t>()).closed_with(CloseCode::UNSUPPORTED));
}

OBDUCK_TEST(a_device_that_is_not_a_command_target_closes_command_request_unsupported) {
    CtlDispatcher gauge;
    OBDUCK_CHECK(!gauge.handles_commands());
    const obduck_ctl_CommandRequest get_status = get_status_with(ZERO_BOOT_NONCE);
    OBDUCK_CHECK(ask(gauge, command_envelope(get_status, false), false)
                     .closed_with(CloseCode::UNSUPPORTED));
    OBDUCK_CHECK(ask(gauge, command_envelope(get_status, true), true)
                     .closed_with(CloseCode::UNSUPPORTED_CRITICAL));
    const obduck_ctl_CommandRequest mutation =
        command_with(obduck_ctl_CommandRequest_set_streaming_tag);
    OBDUCK_CHECK(ask(gauge, command_envelope(mutation)).closed_with(CloseCode::UNSUPPORTED));
    // It still answers echo.
    const std::vector<uint8_t> payload = pattern(16, 3);
    OBDUCK_CHECK(echoed(ask(gauge, echo_envelope(4, payload)), 4, payload));
}

OBDUCK_TEST(a_message_that_does_not_decode_as_its_type_closes_malformed) {
    Hub hub;
    const std::vector<uint8_t> garbage = {0x12, 0x09, 0x01};
    OBDUCK_CHECK(ask(hub.dispatcher, envelope(ECHO_REQUEST, false, garbage))
                     .closed_with(CloseCode::MALFORMED));
    OBDUCK_CHECK(ask(hub.dispatcher, envelope(COMMAND_REQUEST, false, garbage))
                     .closed_with(CloseCode::MALFORMED));
    // An echo payload over 1024 bytes: tag 2, length 1025.
    std::vector<uint8_t> long_echo = {0x12, 0x81, 0x08};
    long_echo.resize(long_echo.size() + 1025, 0x55);
    OBDUCK_CHECK(ask(hub.dispatcher, envelope(ECHO_REQUEST, false, long_echo))
                     .closed_with(CloseCode::MALFORMED));
    // A sender ID or a boot nonce longer than 16 bytes fails on nanopb's bound: tag 1 or tag 4,
    // length 17.
    std::vector<uint8_t> long_sender = {0x0a, 0x11};
    long_sender.resize(long_sender.size() + 17, 0xc1);
    OBDUCK_CHECK(ask(hub.dispatcher, envelope(COMMAND_REQUEST, false, long_sender))
                     .closed_with(CloseCode::MALFORMED));
    std::vector<uint8_t> long_nonce = {0x22, 0x11};
    long_nonce.resize(long_nonce.size() + 17, 0x5a);
    OBDUCK_CHECK(ask(hub.dispatcher, envelope(COMMAND_REQUEST, false, long_nonce))
                     .closed_with(CloseCode::MALFORMED));
    OBDUCK_CHECK_EQ(hub.dispatcher.counters().malformed, 5u);
    OBDUCK_CHECK_EQ(hub.dispatcher.counters().echoes, 0u);
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
}

OBDUCK_TEST(a_request_without_a_peer_closes_internal_error) {
    Hub hub;
    const std::vector<uint8_t> payload = pattern(8, 4);
    OBDUCK_CHECK(ask(hub.dispatcher, nullptr, echo_envelope(1, payload), false, 0)
                     .closed_with(CloseCode::INTERNAL_ERROR));
    OBDUCK_CHECK_EQ(hub.dispatcher.counters().internal_errors, 1u);
}

// --- Echo ---------------------------------------------------------------------------------------

OBDUCK_TEST(echo_returns_the_sequence_and_the_payload_byte_for_byte) {
    CtlDispatcher dispatcher;
    const std::size_t lengths[] = {0, 1, 64, 200, 211, 212, 600, 1023, 1024};
    uint32_t sequence = 0;
    uint64_t now = 0;
    for (const std::size_t length : lengths) {
        const std::vector<uint8_t> payload = pattern(length, static_cast<uint8_t>(length));
        const Answer answer = ask(dispatcher, echo_envelope(sequence, payload), false, now);
        OBDUCK_CHECK(echoed(answer, sequence, payload));
        sequence = sequence * 7 + 1;
        now = now + ECHO_REFILL_US;
    }
    // The largest sequence, and a 1024-byte payload, still fit one ctl message.
    const std::vector<uint8_t> payload = pattern(1024, 9);
    const Answer answer = ask(dispatcher, echo_envelope(0xffffffffu, payload), false, now);
    OBDUCK_CHECK(echoed(answer, 0xffffffffu, payload));
    OBDUCK_CHECK(answer.bytes.size() <= MAX_MESSAGE_BYTES);
    OBDUCK_CHECK_EQ(dispatcher.counters().echoes, 10u);
}

OBDUCK_TEST(a_critical_echo_is_answered) {
    CtlDispatcher dispatcher;
    const std::vector<uint8_t> payload = pattern(30, 5);
    OBDUCK_CHECK(echoed(ask(dispatcher, echo_envelope(77, payload, true), true), 77, payload));
}

OBDUCK_TEST(the_echo_bucket_holds_ten_and_gets_one_back_per_100_ms) {
    CtlDispatcher dispatcher;
    const std::vector<uint8_t> payload = pattern(8, 6);
    const uint64_t start = 5 * MS;
    for (uint32_t index = 0; index < ECHO_BUCKET_TOKENS; ++index) {
        OBDUCK_CHECK(ask(dispatcher, echo_envelope(index, payload), false, start).responded());
    }
    OBDUCK_CHECK(ask(dispatcher, echo_envelope(10, payload), false, start)
                     .closed_with(CloseCode::RATE_LIMITED));
    // One microsecond short of the boundary, still none.
    OBDUCK_CHECK(ask(dispatcher, echo_envelope(11, payload), false, start + ECHO_REFILL_US - 1)
                     .closed_with(CloseCode::RATE_LIMITED));
    // At the boundary, exactly one.
    OBDUCK_CHECK(ask(dispatcher, echo_envelope(12, payload), false, start + ECHO_REFILL_US)
                     .responded());
    OBDUCK_CHECK(ask(dispatcher, echo_envelope(13, payload), false, start + ECHO_REFILL_US)
                     .closed_with(CloseCode::RATE_LIMITED));
    // The next one is counted from the last refill, not from the refused echo.
    OBDUCK_CHECK(ask(dispatcher, echo_envelope(14, payload), false, start + 2 * ECHO_REFILL_US - 1)
                     .closed_with(CloseCode::RATE_LIMITED));
    OBDUCK_CHECK(ask(dispatcher, echo_envelope(15, payload), false, start + 2 * ECHO_REFILL_US)
                     .responded());
    // 350 ms on: three more, and the remaining 50 ms carries over, so a fourth comes 50 ms
    // later rather than 100.
    const uint64_t later = start + 2 * ECHO_REFILL_US + 350 * MS;
    for (uint32_t index = 0; index < 3; ++index) {
        OBDUCK_CHECK(ask(dispatcher, echo_envelope(20 + index, payload), false, later).responded());
    }
    OBDUCK_CHECK(ask(dispatcher, echo_envelope(23, payload), false, later)
                     .closed_with(CloseCode::RATE_LIMITED));
    OBDUCK_CHECK(ask(dispatcher, echo_envelope(24, payload), false, later + 50 * MS).responded());
    OBDUCK_CHECK_EQ(dispatcher.counters().echoes, 16u);
    OBDUCK_CHECK_EQ(dispatcher.counters().echoes_rate_limited, 5u);
}

OBDUCK_TEST(a_full_echo_bucket_banks_nothing) {
    CtlDispatcher dispatcher;
    const std::vector<uint8_t> payload = pattern(8, 7);
    OBDUCK_CHECK(ask(dispatcher, echo_envelope(0, payload), false, 0).responded());
    // A minute idle refills the bucket to ten, and no further.
    const uint64_t later = 60000 * MS;
    for (uint32_t index = 0; index < ECHO_BUCKET_TOKENS; ++index) {
        OBDUCK_CHECK(ask(dispatcher, echo_envelope(index, payload), false, later).responded());
    }
    OBDUCK_CHECK(ask(dispatcher, echo_envelope(99, payload), false, later)
                     .closed_with(CloseCode::RATE_LIMITED));
}

OBDUCK_TEST(each_peer_has_its_own_echo_bucket) {
    CtlDispatcher dispatcher;
    const Peer first = peer_with(0x20, GAUGE_ID);
    const Peer second = peer_with(0x21, HUB_ID);
    const std::vector<uint8_t> payload = pattern(8, 8);
    for (uint32_t index = 0; index < ECHO_BUCKET_TOKENS; ++index) {
        OBDUCK_CHECK(ask(dispatcher, &first, echo_envelope(index, payload), false, 0).responded());
    }
    OBDUCK_CHECK(ask(dispatcher, &first, echo_envelope(10, payload), false, 0)
                     .closed_with(CloseCode::RATE_LIMITED));
    // The second peer's bucket is untouched by the first's.
    for (uint32_t index = 0; index < ECHO_BUCKET_TOKENS; ++index) {
        OBDUCK_CHECK(
            ask(dispatcher, &second, echo_envelope(index, payload), false, 30 * MS).responded());
    }
    OBDUCK_CHECK(ask(dispatcher, &second, echo_envelope(10, payload), false, 30 * MS)
                     .closed_with(CloseCode::RATE_LIMITED));
    // Each refills on its own clock: at 100 ms the first has one back and the second none.
    OBDUCK_CHECK(
        ask(dispatcher, &first, echo_envelope(11, payload), false, ECHO_REFILL_US).responded());
    OBDUCK_CHECK(ask(dispatcher, &second, echo_envelope(11, payload), false, ECHO_REFILL_US)
                     .closed_with(CloseCode::RATE_LIMITED));
    OBDUCK_CHECK(ask(dispatcher, &second, echo_envelope(12, payload), false,
                     30 * MS + ECHO_REFILL_US)
                     .responded());
}

OBDUCK_TEST(an_echo_from_a_peer_past_the_bucket_table_is_rate_limited) {
    CtlDispatcher dispatcher;
    const std::vector<uint8_t> payload = pattern(8, 9);
    for (std::size_t index = 0; index < MAX_CTL_PEERS; ++index) {
        const Peer peer = peer_with(static_cast<uint8_t>(0x20 + index), GAUGE_ID);
        OBDUCK_CHECK(ask(dispatcher, &peer, echo_envelope(1, payload), false, 0).responded());
    }
    const Peer extra = peer_with(0x40, GAUGE_ID);
    OBDUCK_CHECK(ask(dispatcher, &extra, echo_envelope(1, payload), false, 0)
                     .closed_with(CloseCode::RATE_LIMITED));
}

// --- GetStatus ---------------------------------------------------------------------------------

OBDUCK_TEST(get_status_with_the_zero_nonce_answers_this_boots_status_report) {
    Hub hub;
    const Answer answer = ask(hub.dispatcher, command_envelope(get_status_with(ZERO_BOOT_NONCE)));
    OBDUCK_CHECK(reports_this_boot(answer));
    OBDUCK_CHECK_EQ(hub.state.fills, 1);
    OBDUCK_CHECK_EQ(hub.dispatcher.counters().status_reports, 1u);
    // GetStatus is not a mutation: nothing enters the result cache.
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(get_status_with_the_current_nonce_answers_a_status_report) {
    Hub hub;
    OBDUCK_CHECK(
        reports_this_boot(ask(hub.dispatcher, command_envelope(get_status_with(BOOT_NONCE)))));
}

OBDUCK_TEST(get_status_with_a_stale_nonce_answers_wrong_state) {
    Hub hub;
    const Answer answer = ask(hub.dispatcher, command_envelope(get_status_with(OLD_BOOT_NONCE)));
    OBDUCK_CHECK(
        is_result(answer, obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE, DetailCode::NONE));
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
}

OBDUCK_TEST(get_status_from_a_target_with_no_boot_identity_answers_internal_error) {
    Hub hub;
    hub.target.report_random_fault();
    const Answer answer = ask(hub.dispatcher, command_envelope(get_status_with(ZERO_BOOT_NONCE)));
    OBDUCK_CHECK(
        is_result(answer, obduck_ctl_StatusCode_STATUS_CODE_INTERNAL_ERROR, DetailCode::NONE));
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
}

OBDUCK_TEST(a_critical_get_status_is_answered) {
    Hub hub;
    OBDUCK_CHECK(reports_this_boot(
        ask(hub.dispatcher, command_envelope(get_status_with(ZERO_BOOT_NONCE), true), true)));
}

// --- The field checks -------------------------------------------------------------------------

OBDUCK_TEST(a_short_boot_nonce_is_refused_and_never_padded_into_the_wildcard) {
    Hub hub;
    // Absent, one byte, and fifteen zero bytes: each copied into a zeroed array would be the
    // all-zero GetStatus wildcard, and would be answered.
    const pb_size_t lengths[] = {0, 1, 15};
    for (const pb_size_t length : lengths) {
        obduck_ctl_CommandRequest command = get_status_with(ZERO_BOOT_NONCE);
        command.boot_nonce.size = length;
        const Answer answer = ask(hub.dispatcher, command_envelope(command));
        OBDUCK_CHECK(is_result(answer, obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                               DetailCode::INVALID_IDENTIFIER));
    }
    // A prefix of the real nonce is no better.
    obduck_ctl_CommandRequest prefix = get_status_with(BOOT_NONCE);
    prefix.boot_nonce.size = 15;
    OBDUCK_CHECK(is_result(ask(hub.dispatcher, command_envelope(prefix)),
                           obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                           DetailCode::INVALID_IDENTIFIER));
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
    OBDUCK_CHECK_EQ(hub.dispatcher.counters().results_with(
                        obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT),
                    4u);
}

OBDUCK_TEST(a_short_sender_id_is_refused_permission_denied) {
    Hub hub;
    // Absent, and the peer's own ID one byte short.
    const pb_size_t lengths[] = {0, 15};
    for (const pb_size_t length : lengths) {
        obduck_ctl_CommandRequest command = get_status_with(ZERO_BOOT_NONCE);
        command.sender_id.size = length;
        const Answer answer = ask(hub.dispatcher, command_envelope(command));
        OBDUCK_CHECK(is_result(answer, obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                               DetailCode::INVALID_IDENTIFIER));
    }
    // A peer whose ID ends in a zero byte, and a sender ID of its first fifteen: the decoder
    // leaves the sixteenth byte zero, so only the length tells them apart.
    SenderId trailing_zero = GAUGE_ID;
    trailing_zero[15] = 0x00;
    const Peer peer = peer_with(0x22, trailing_zero);
    obduck_ctl_CommandRequest command = get_status_with(ZERO_BOOT_NONCE);
    std::memcpy(command.sender_id.bytes, trailing_zero.data(), 16);
    command.sender_id.size = 15;
    OBDUCK_CHECK(is_result(ask(hub.dispatcher, &peer, command_envelope(command), false, 0),
                           obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                           DetailCode::INVALID_IDENTIFIER));
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
}

OBDUCK_TEST(a_sender_id_that_is_not_the_peers_is_refused_permission_denied) {
    Hub hub;
    // Another device's ID, the Hub's own, and the peer's with one bit changed.
    SenderId flipped = GAUGE_ID;
    flipped[15] = static_cast<uint8_t>(flipped[15] ^ 0x01);
    const SenderId others[] = {HUB_ID, flipped};
    for (const SenderId& other : others) {
        obduck_ctl_CommandRequest command = get_status_with(ZERO_BOOT_NONCE);
        std::memcpy(command.sender_id.bytes, other.data(), 16);
        OBDUCK_CHECK(is_result(ask(hub.dispatcher, command_envelope(command)),
                               obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                               DetailCode::INVALID_IDENTIFIER));
    }
    // The same request from the peer whose ID it names is answered: the check is against the
    // authenticated peer, not against a list.
    obduck_ctl_CommandRequest as_hub = get_status_with(ZERO_BOOT_NONCE);
    std::memcpy(as_hub.sender_id.bytes, HUB_ID.data(), 16);
    const Peer hub_peer = peer_with(0x30, HUB_ID);
    const Answer answer = ask(hub.dispatcher, &hub_peer, command_envelope(as_hub), false, 0);
    OBDUCK_CHECK(reports_this_boot(answer));
    OBDUCK_CHECK_EQ(hub.state.fills, 1);
}

OBDUCK_TEST(a_zero_request_id_is_refused_invalid_argument) {
    Hub hub;
    obduck_ctl_CommandRequest command = get_status_with(ZERO_BOOT_NONCE);
    command.request_id = 0;
    OBDUCK_CHECK(is_result(ask(hub.dispatcher, command_envelope(command)),
                           obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                           DetailCode::MALFORMED_PAYLOAD, 0));
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
}

OBDUCK_TEST(an_unset_command_is_refused_and_never_treated_as_nothing_to_do) {
    Hub hub;
    obduck_ctl_CommandRequest command = get_status_with(ZERO_BOOT_NONCE);
    command.which_command = 0;
    OBDUCK_CHECK(is_result(ask(hub.dispatcher, command_envelope(command)),
                           obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED,
                           DetailCode::UNKNOWN_MESSAGE_TYPE));
    // A command from a newer schema, field 17, is skipped by the decoder and leaves the oneof
    // unset: refused the same way.
    std::vector<uint8_t> body =
        encode_message(obduck_ctl_CommandRequest_fields, get_status_with(ZERO_BOOT_NONCE));
    body.resize(body.size() - 2);
    const std::vector<uint8_t> newer = {0x8a, 0x01, 0x02, 0x08, 0x01};
    body.insert(body.end(), newer.begin(), newer.end());
    OBDUCK_CHECK(is_result(ask(hub.dispatcher, envelope(COMMAND_REQUEST, false, body)),
                           obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED,
                           DetailCode::UNKNOWN_MESSAGE_TYPE));
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
}

OBDUCK_TEST(get_log_status_is_unsupported_in_this_build) {
    Hub hub;
    const obduck_ctl_CommandRequest command =
        command_with(obduck_ctl_CommandRequest_get_log_status_tag);
    OBDUCK_CHECK(is_result(ask(hub.dispatcher, command_envelope(command)),
                           obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED,
                           DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD));
}

// --- Mutations (D-048) -------------------------------------------------------------------------

OBDUCK_TEST(every_mutation_with_every_field_valid_is_refused_and_changes_nothing) {
    Hub hub;
    // The nonce is this boot's, as a GetStatus has just reported it.
    OBDUCK_CHECK(reports_this_boot(
        ask(hub.dispatcher, command_envelope(get_status_with(ZERO_BOOT_NONCE)))));
    const int fills_before = hub.state.fills;

    uint32_t request_id = REQUEST_ID;
    for (const pb_size_t tag : MUTATIONS) {
        obduck_ctl_CommandRequest command = command_with(tag);
        command.request_id = request_id;
        const Answer answer = ask(hub.dispatcher, command_envelope(command));
        OBDUCK_CHECK(is_result(answer, obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                               DetailCode::LOCAL_USB_ONLY, request_id));
        // The same request again, as a retry would send it: the same refusal, never a result
        // from the cache.
        OBDUCK_CHECK(is_result(ask(hub.dispatcher, command_envelope(command)),
                               obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                               DetailCode::LOCAL_USB_ONLY, request_id));
        request_id = request_id + 1;
    }
    // Nothing changed, nothing was recorded, and the status was not even read.
    OBDUCK_CHECK(hub.state.streaming);
    OBDUCK_CHECK_EQ(hub.state.state_revision, 7u);
    OBDUCK_CHECK_EQ(hub.state.fills, fills_before);
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(hub.dispatcher.counters().results_with(
                        obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED),
                    10u);
    // A GetStatus after them reports the same state and revision.
    OBDUCK_CHECK(reports_this_boot(
        ask(hub.dispatcher, command_envelope(get_status_with(BOOT_NONCE)))));
}

OBDUCK_TEST(a_mutation_is_refused_before_its_nonce_or_request_id_is_read) {
    Hub hub;
    for (const pb_size_t tag : MUTATIONS) {
        // The zero nonce, a stale one, a short one, and a zero request ID: each would draw its
        // own refusal from a later check. A mutation draws D-048's, whatever else it carries.
        obduck_ctl_CommandRequest zero = command_with(tag);
        std::memset(zero.boot_nonce.bytes, 0, 16);
        obduck_ctl_CommandRequest stale = command_with(tag);
        std::memcpy(stale.boot_nonce.bytes, OLD_BOOT_NONCE.data(), 16);
        obduck_ctl_CommandRequest short_nonce = command_with(tag);
        short_nonce.boot_nonce.size = 3;
        obduck_ctl_CommandRequest no_id = command_with(tag);
        no_id.request_id = 0;
        const obduck_ctl_CommandRequest commands[] = {zero, stale, short_nonce, no_id};
        for (const obduck_ctl_CommandRequest& command : commands) {
            OBDUCK_CHECK(is_result(ask(hub.dispatcher, command_envelope(command)),
                                   obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                                   DetailCode::LOCAL_USB_ONLY, command.request_id));
        }
    }
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_mutation_naming_another_sender_is_refused_by_the_sender_rule_first) {
    Hub hub;
    obduck_ctl_CommandRequest command = command_with(obduck_ctl_CommandRequest_set_streaming_tag);
    std::memcpy(command.sender_id.bytes, HUB_ID.data(), 16);
    OBDUCK_CHECK(is_result(ask(hub.dispatcher, command_envelope(command)),
                           obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                           DetailCode::INVALID_IDENTIFIER));
    OBDUCK_CHECK(hub.state.streaming);
}

OBDUCK_TEST(a_critical_mutation_is_refused_like_any_other) {
    Hub hub;
    const obduck_ctl_CommandRequest command =
        command_with(obduck_ctl_CommandRequest_stop_log_tag);
    OBDUCK_CHECK(is_result(ask(hub.dispatcher, command_envelope(command, true), true),
                           obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                           DetailCode::LOCAL_USB_ONLY));
}

// --- The local-only surfaces (G2 item 7) -------------------------------------------------------
//
// docs/17-mvp-usb-protocol.md § Local-only safety surfaces: SetCanMode and SetDiagnosticPoller
// are accepted only on the Hub's directly attached USB, and "there is no radio message that
// tunnels or aliases them". This is the radio dispatcher production runs, so each way such a
// request could arrive over the radio is refused here: under its USB type number used as a ctl
// type, as a command number control.proto does not have, and as a command added to
// control.proto, which the last test turns into a failure that names the rule.

namespace {

constexpr uint32_t USB_SET_CAN_MODE = obduck_usb_UsbMessageType_USB_MESSAGE_TYPE_SET_CAN_MODE;
constexpr uint32_t USB_SET_DIAGNOSTIC_POLLER =
    obduck_usb_UsbMessageType_USB_MESSAGE_TYPE_SET_DIAGNOSTIC_POLLER;

constexpr uint32_t WIRE_VARINT = 0;
constexpr uint32_t WIRE_LENGTH_DELIMITED = 2;

void append_varint(std::vector<uint8_t>& out, uint64_t value) {
    while (value >= 0x80) {
        out.push_back(static_cast<uint8_t>(value | 0x80));
        value = value >> 7;
    }
    out.push_back(static_cast<uint8_t>(value));
}

void append_key(std::vector<uint8_t>& out, uint32_t field_number, uint32_t wire_type) {
    append_varint(out, (static_cast<uint64_t>(field_number) << 3) | wire_type);
}

// usb.proto registers both type numbers and defines neither payload, so these are the shapes a
// sender would plausibly use: the unrestricted CAN mode, and a poller switched on for two PIDs
// at 10 Hz.
std::vector<uint8_t> can_mode_body() {
    std::vector<uint8_t> body;
    append_key(body, 1, WIRE_VARINT);
    append_varint(body, obduck_ctl_CanMode_CAN_MODE_UNRESTRICTED);
    return body;
}

std::vector<uint8_t> poller_body() {
    std::vector<uint8_t> body;
    append_key(body, 1, WIRE_VARINT);
    append_varint(body, 1);
    append_key(body, 2, WIRE_LENGTH_DELIMITED);
    append_varint(body, 2);
    body.push_back(0x0c);
    body.push_back(0x0d);
    append_key(body, 3, WIRE_VARINT);
    append_varint(body, 10);
    return body;
}

// What a local-only type might carry over the radio: its own plausible payload, or a complete
// CommandRequest that the Hub would answer, or refuse, had it arrived as COMMAND_REQUEST.
std::vector<std::vector<uint8_t>> local_only_bodies() {
    return {can_mode_body(),
            poller_body(),
            encode_message(obduck_ctl_CommandRequest_fields, get_status_with(ZERO_BOOT_NONCE)),
            encode_message(obduck_ctl_CommandRequest_fields,
                           command_with(obduck_ctl_CommandRequest_set_streaming_tag)),
            std::vector<uint8_t>()};
}

// A CommandRequest valid in every field but its command: field `field_number`, which
// control.proto does not have, carrying `value` under `wire_type`.
std::vector<uint8_t> command_with_unknown_field(uint32_t field_number, uint32_t wire_type,
                                                const std::vector<uint8_t>& value,
                                                const BootNonce& nonce, uint32_t request_id) {
    obduck_ctl_CommandRequest command = get_status_with(nonce);
    command.which_command = 0;
    command.request_id = request_id;
    std::vector<uint8_t> body = encode_message(obduck_ctl_CommandRequest_fields, command);
    append_key(body, field_number, wire_type);
    if (wire_type == WIRE_LENGTH_DELIMITED) {
        append_varint(body, value.size());
    }
    body.insert(body.end(), value.begin(), value.end());
    return body;
}

uint32_t command_results_total(const DispatchCounters& counters) {
    uint32_t total = 0;
    for (const uint32_t count : counters.command_results) {
        total = total + count;
    }
    return total;
}

// Sends every local-only type with every body, critical and not, and expects each closed by
// its type alone. Returns the first that was not, described, or nothing; `sent` counts each.
std::string send_local_only_types(CtlDispatcher& dispatcher, uint32_t& sent) {
    const uint32_t types[] = {USB_SET_CAN_MODE, USB_SET_DIAGNOSTIC_POLLER};
    const std::vector<std::vector<uint8_t>> bodies = local_only_bodies();
    std::string first_failure;
    sent = 0;
    for (const uint32_t type : types) {
        for (std::size_t body = 0; body < bodies.size(); ++body) {
            const bool closed = ask(dispatcher, envelope(type, false, bodies[body]), false)
                                    .closed_with(CloseCode::UNSUPPORTED);
            const bool closed_critical =
                ask(dispatcher, envelope(type, true, bodies[body]), true)
                    .closed_with(CloseCode::UNSUPPORTED_CRITICAL);
            if (first_failure.empty() && !(closed && closed_critical)) {
                first_failure = "type " + std::to_string(type) + ", body " +
                                std::to_string(body) + (closed ? ", critical" : "") +
                                " was not closed by its type";
            }
            sent = sent + 1;
        }
    }
    return first_failure;
}

}  // namespace

OBDUCK_TEST(the_usb_can_mode_and_poller_types_close_unsupported_on_the_hub_and_act_on_nothing) {
    Hub hub;
    uint32_t sent = 0;
    OBDUCK_CHECK_EQ(send_local_only_types(hub.dispatcher, sent), std::string());

    // Closed on the type alone: no body decoded, nothing answered, no echo token spent.
    const DispatchCounters counters = hub.dispatcher.counters();
    OBDUCK_CHECK_EQ(counters.unsupported, sent);
    OBDUCK_CHECK_EQ(counters.unsupported_critical, sent);
    OBDUCK_CHECK_EQ(counters.malformed, 0u);
    OBDUCK_CHECK_EQ(counters.status_reports, 0u);
    OBDUCK_CHECK_EQ(command_results_total(counters), 0u);
    OBDUCK_CHECK_EQ(counters.echoes, 0u);
    // Nothing reached the Hub: no status read, nothing recorded, no state changed.
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), static_cast<std::size_t>(0));
    OBDUCK_CHECK(hub.state.streaming);
    OBDUCK_CHECK_EQ(hub.state.state_revision, 7u);
    const std::vector<uint8_t> payload = pattern(8, 10);
    for (uint32_t index = 0; index < ECHO_BUCKET_TOKENS; ++index) {
        OBDUCK_CHECK(ask(hub.dispatcher, echo_envelope(index, payload)).responded());
    }
    OBDUCK_CHECK(
        ask(hub.dispatcher, echo_envelope(10, payload)).closed_with(CloseCode::RATE_LIMITED));
    // The same Hub still answers a GetStatus with the state it had.
    OBDUCK_CHECK(reports_this_boot(
        ask(hub.dispatcher, command_envelope(get_status_with(ZERO_BOOT_NONCE)))));
}

OBDUCK_TEST(the_usb_can_mode_and_poller_types_close_unsupported_on_a_gauge) {
    CtlDispatcher gauge;
    uint32_t sent = 0;
    OBDUCK_CHECK_EQ(send_local_only_types(gauge, sent), std::string());
    const DispatchCounters counters = gauge.counters();
    OBDUCK_CHECK_EQ(counters.unsupported, sent);
    OBDUCK_CHECK_EQ(counters.unsupported_critical, sent);
    OBDUCK_CHECK_EQ(counters.malformed, 0u);
    OBDUCK_CHECK_EQ(counters.echoes, 0u);
    const std::vector<uint8_t> payload = pattern(16, 11);
    OBDUCK_CHECK(echoed(ask(gauge, echo_envelope(5, payload)), 5, payload));
}

OBDUCK_TEST(a_command_number_control_proto_lacks_is_unsupported_whatever_it_carries) {
    Hub hub;
    // A CAN mode as a submessage and as a bare varint, and a poller, under command numbers past
    // the seven: each decodes with the oneof unset, which is refused, never treated as nothing
    // to do. The nonce does not matter, because the command is refused before it is read.
    struct Carried {
        uint32_t wire_type;
        std::vector<uint8_t> value;
    };
    std::vector<uint8_t> bare_mode;
    append_varint(bare_mode, obduck_ctl_CanMode_CAN_MODE_UNRESTRICTED);
    const Carried carried[] = {{WIRE_LENGTH_DELIMITED, can_mode_body()},
                               {WIRE_LENGTH_DELIMITED, poller_body()},
                               {WIRE_VARINT, bare_mode}};
    const BootNonce nonces[] = {BOOT_NONCE, ZERO_BOOT_NONCE, OLD_BOOT_NONCE};
    const bool criticals[] = {false, true};

    uint32_t request_id = REQUEST_ID;
    uint32_t sent = 0;
    for (uint32_t field_number = 17; field_number <= 20; ++field_number) {
        for (const Carried& entry : carried) {
            for (const BootNonce& nonce : nonces) {
                for (const bool critical : criticals) {
                    const std::vector<uint8_t> body = command_with_unknown_field(
                        field_number, entry.wire_type, entry.value, nonce, request_id);
                    const Answer answer =
                        ask(hub.dispatcher, envelope(COMMAND_REQUEST, critical, body), critical);
                    OBDUCK_CHECK(is_result(answer, obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED,
                                           DetailCode::UNKNOWN_MESSAGE_TYPE, request_id));
                    request_id = request_id + 1;
                    sent = sent + 1;
                }
            }
        }
    }
    const DispatchCounters counters = hub.dispatcher.counters();
    OBDUCK_CHECK_EQ(counters.results_with(obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED), sent);
    OBDUCK_CHECK_EQ(command_results_total(counters), sent);
    OBDUCK_CHECK_EQ(counters.status_reports, 0u);
    OBDUCK_CHECK_EQ(counters.malformed, 0u);
    OBDUCK_CHECK_EQ(hub.state.fills, 0);
    OBDUCK_CHECK_EQ(hub.target.cached_entry_count(), static_cast<std::size_t>(0));
    OBDUCK_CHECK(hub.state.streaming);
}

OBDUCK_TEST(command_request_holds_exactly_its_four_fields_and_seven_commands) {
    // Read from the descriptor nanopb decodes with, so what is pinned is what the radio parses.
    std::string fields;
    std::string commands;
    pb_field_iter_t field;
    const obduck_ctl_CommandRequest command = obduck_ctl_CommandRequest_init_zero;
    if (pb_field_iter_begin_const(&field, obduck_ctl_CommandRequest_fields, &command)) {
        do {
            std::string& list = PB_HTYPE(field.type) == PB_HTYPE_ONEOF ? commands : fields;
            list += (list.empty() ? "" : " ") + std::to_string(field.tag);
        } while (pb_field_iter_next(&field));
    }
    if (fields != "1 2 3 4" || commands != "10 11 12 13 14 15 16") {
        obduck::test::report_failure(
            __FILE__, __LINE__,
            "control.proto's CommandRequest now has fields [" + fields + "] and commands [" +
                commands +
                "], where this test expects [1 2 3 4] and [10 11 12 13 14 15 16]. Every "
                "CommandRequest can arrive over the radio, through ctl_dispatch. docs/17 "
                "§ Local-only safety surfaces: SetCanMode and SetDiagnosticPoller are accepted "
                "only on the Hub's USB, and there is no radio message that tunnels or aliases "
                "them. Decide how the radio treats the new field or command (D-048) before "
                "changing this list, MUTATIONS above, and the permission switch in "
                "ctl_dispatch/src/dispatcher.cpp together.");
    }
}

// --- The client --------------------------------------------------------------------------------

OBDUCK_TEST(the_client_builds_a_get_status_the_hub_answers) {
    CtlClient client;
    Hub hub;
    static uint8_t out[MAX_MESSAGE_BYTES];
    const std::size_t length = client.build_get_status(GAUGE_ID, REQUEST_ID, ZERO_BOOT_NONCE,
                                                       out, sizeof(out));
    OBDUCK_CHECK(length > 0);
    const std::vector<uint8_t> message(out, out + length);

    // Read back with nanopb directly: a non-critical CommandRequest naming the Gauge.
    obduck_ctl_CtlEnvelope envelope_read = obduck_ctl_CtlEnvelope_init_zero;
    pb_istream_t stream = pb_istream_from_buffer(message.data(), message.size());
    OBDUCK_CHECK(pb_decode(&stream, obduck_ctl_CtlEnvelope_fields, &envelope_read));
    OBDUCK_CHECK_EQ(envelope_read.msg_type, COMMAND_REQUEST);
    OBDUCK_CHECK(!envelope_read.critical);
    obduck_ctl_CommandRequest command = obduck_ctl_CommandRequest_init_zero;
    pb_istream_t body = pb_istream_from_buffer(envelope_read.body.bytes, envelope_read.body.size);
    OBDUCK_CHECK(pb_decode(&body, obduck_ctl_CommandRequest_fields, &command));
    OBDUCK_CHECK_EQ(command.which_command, obduck_ctl_CommandRequest_get_status_tag);
    OBDUCK_CHECK_EQ(command.request_id, REQUEST_ID);
    OBDUCK_CHECK_EQ(command.sender_id.size, 16);
    OBDUCK_CHECK(std::memcmp(command.sender_id.bytes, GAUGE_ID.data(), 16) == 0);
    // The zero nonce is sent as sixteen zero bytes, not omitted.
    OBDUCK_CHECK_EQ(command.boot_nonce.size, 16);
    OBDUCK_CHECK(std::memcmp(command.boot_nonce.bytes, ZERO_BOOT_NONCE.data(), 16) == 0);

    const Answer answer = ask(hub.dispatcher, message);
    CommandAnswer read;
    OBDUCK_CHECK(client.read_get_status_answer(answer.bytes.data(), answer.bytes.size(),
                                               REQUEST_ID, read) == AnswerStatus::OK);
    OBDUCK_CHECK(read.is_report());
    OBDUCK_CHECK(std::memcmp(read.report.boot_nonce.bytes, BOOT_NONCE.data(), 16) == 0);
    OBDUCK_CHECK_EQ(read.report.state_revision, 7u);
}

OBDUCK_TEST(the_client_refuses_to_build_what_it_cannot) {
    CtlClient client;
    static uint8_t out[MAX_MESSAGE_BYTES];
    // A zero request ID.
    OBDUCK_CHECK_EQ(client.build_get_status(GAUGE_ID, 0, ZERO_BOOT_NONCE, out, sizeof(out)),
                    static_cast<std::size_t>(0));
    // No room.
    OBDUCK_CHECK_EQ(client.build_get_status(GAUGE_ID, REQUEST_ID, ZERO_BOOT_NONCE, out, 10),
                    static_cast<std::size_t>(0));
    // An echo payload over 1024 bytes, a null payload with a length, and no room.
    const std::vector<uint8_t> payload = pattern(1025, 1);
    OBDUCK_CHECK_EQ(client.build_echo(1, payload.data(), 1025, out, sizeof(out)),
                    static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(client.build_echo(1, nullptr, 4, out, sizeof(out)),
                    static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(client.build_echo(1, payload.data(), 600, out, 300),
                    static_cast<std::size_t>(0));
}

OBDUCK_TEST(the_client_builds_an_echo_and_reads_its_answer) {
    CtlClient client;
    CtlDispatcher dispatcher;
    static uint8_t out[MAX_MESSAGE_BYTES];
    const std::size_t lengths[] = {0, 200, 1024};
    uint32_t sequence = 40;
    for (const std::size_t length : lengths) {
        const std::vector<uint8_t> payload = pattern(length, 2);
        const std::size_t size =
            client.build_echo(sequence, payload.data(), payload.size(), out, sizeof(out));
        OBDUCK_CHECK(size > 0);
        // What the client built is what an independent encoder builds.
        OBDUCK_CHECK(std::vector<uint8_t>(out, out + size) == echo_envelope(sequence, payload));
        const Answer answer = ask(dispatcher, std::vector<uint8_t>(out, out + size), false,
                                  sequence * ECHO_REFILL_US);
        static obduck_ctl_EchoResponse response;
        OBDUCK_CHECK(client.read_echo_answer(answer.bytes.data(), answer.bytes.size(), sequence,
                                             response) == AnswerStatus::OK);
        OBDUCK_CHECK_EQ(response.sequence, sequence);
        OBDUCK_CHECK_EQ(static_cast<std::size_t>(response.payload.size), length);
        OBDUCK_CHECK(length == 0 ||
                     std::memcmp(response.payload.bytes, payload.data(), length) == 0);
        sequence = sequence + 1;
    }
}

OBDUCK_TEST(a_command_answer_must_fit_its_request) {
    CtlClient client;
    Hub hub;
    CommandAnswer read;

    // A refusal to a GetStatus is read as a CommandResult.
    const Answer stale = ask(hub.dispatcher, command_envelope(get_status_with(OLD_BOOT_NONCE)));
    OBDUCK_CHECK(client.read_get_status_answer(stale.bytes.data(), stale.bytes.size(), REQUEST_ID,
                                               read) == AnswerStatus::OK);
    OBDUCK_CHECK(read.is_result());
    OBDUCK_CHECK_EQ(read.result.status, obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE);
    // A CommandResult naming another request.
    OBDUCK_CHECK(client.read_get_status_answer(stale.bytes.data(), stale.bytes.size(),
                                               REQUEST_ID + 1, read) == AnswerStatus::MISMATCH);

    // A StatusReport answers GetStatus and nothing else.
    const Answer report = ask(hub.dispatcher, command_envelope(get_status_with(ZERO_BOOT_NONCE)));
    OBDUCK_CHECK(client.read_command_answer(report.bytes.data(), report.bytes.size(),
                                            obduck_ctl_CommandRequest_set_streaming_tag,
                                            REQUEST_ID, read) == AnswerStatus::WRONG_TYPE);
    // A mutation's refusal is read as its CommandResult.
    const obduck_ctl_CommandRequest mutation =
        command_with(obduck_ctl_CommandRequest_set_streaming_tag);
    const Answer refused = ask(hub.dispatcher, command_envelope(mutation));
    OBDUCK_CHECK(client.read_command_answer(refused.bytes.data(), refused.bytes.size(),
                                            obduck_ctl_CommandRequest_set_streaming_tag,
                                            REQUEST_ID, read) == AnswerStatus::OK);
    OBDUCK_CHECK(read.is_result());
    OBDUCK_CHECK_EQ(read.result.status, obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED);
    OBDUCK_CHECK_EQ(read.result.detail_code, detail_of(DetailCode::LOCAL_USB_ONLY));

    // An EchoResponse answers no command.
    const std::vector<uint8_t> payload = pattern(5, 3);
    const Answer echo = ask(hub.dispatcher, echo_envelope(9, payload));
    OBDUCK_CHECK(client.read_get_status_answer(echo.bytes.data(), echo.bytes.size(), REQUEST_ID,
                                               read) == AnswerStatus::WRONG_TYPE);

    // An envelope that does not decode, and a StatusReport whose body does not.
    const std::vector<uint8_t> broken = {0x08, 0xff};
    OBDUCK_CHECK(client.read_get_status_answer(broken.data(), broken.size(), REQUEST_ID, read) ==
                 AnswerStatus::MALFORMED);
    const std::vector<uint8_t> bad_body = envelope(STATUS_REPORT, false, {0x0a, 0x20, 0x01});
    OBDUCK_CHECK(client.read_get_status_answer(bad_body.data(), bad_body.size(), REQUEST_ID,
                                               read) == AnswerStatus::MALFORMED);
}

OBDUCK_TEST(an_echo_answer_must_fit_its_request) {
    CtlClient client;
    CtlDispatcher dispatcher;
    static obduck_ctl_EchoResponse response;
    const std::vector<uint8_t> payload = pattern(12, 4);
    const Answer answer = ask(dispatcher, echo_envelope(500, payload));
    OBDUCK_CHECK(client.read_echo_answer(answer.bytes.data(), answer.bytes.size(), 501,
                                         response) == AnswerStatus::MISMATCH);
    // A request read as an answer is the wrong type, though it carries the same fields.
    const std::vector<uint8_t> request = echo_envelope(500, payload);
    OBDUCK_CHECK(client.read_echo_answer(request.data(), request.size(), 500, response) ==
                 AnswerStatus::WRONG_TYPE);
    const std::vector<uint8_t> bad_body = envelope(ECHO_RESPONSE, false, {0x12, 0x40});
    OBDUCK_CHECK(client.read_echo_answer(bad_body.data(), bad_body.size(), 500, response) ==
                 AnswerStatus::MALFORMED);
    OBDUCK_CHECK(std::string(obduck::ctl_dispatch::answer_status_name(AnswerStatus::MISMATCH)) ==
                 "MISMATCH");
}
