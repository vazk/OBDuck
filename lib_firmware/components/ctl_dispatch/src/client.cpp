#include "obduck/ctl_dispatch/client.hpp"

#include <cstring>

namespace obduck {
namespace ctl_dispatch {
namespace {

constexpr uint32_t COMMAND_REQUEST = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_REQUEST;
constexpr uint32_t COMMAND_RESULT = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_RESULT;
constexpr uint32_t STATUS_REPORT = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_STATUS_REPORT;
constexpr uint32_t ECHO_REQUEST = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_ECHO_REQUEST;
constexpr uint32_t ECHO_RESPONSE = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_ECHO_RESPONSE;

}  // namespace

const char* answer_status_name(AnswerStatus status) {
    switch (status) {
        case AnswerStatus::OK:
            return "OK";
        case AnswerStatus::MALFORMED:
            return "MALFORMED";
        case AnswerStatus::WRONG_TYPE:
            return "WRONG_TYPE";
        case AnswerStatus::MISMATCH:
            return "MISMATCH";
    }
    return "UNKNOWN";
}

std::size_t CtlClient::build_command(const obduck_ctl_CommandRequest& command, uint8_t* out,
                                     std::size_t capacity) {
    return encode_envelope(envelope_, COMMAND_REQUEST, false, obduck_ctl_CommandRequest_fields,
                           &command, out, capacity);
}

std::size_t CtlClient::build_get_status(const boot_identity::SenderId& sender_id,
                                        uint32_t request_id,
                                        const boot_identity::BootNonce& boot_nonce, uint8_t* out,
                                        std::size_t capacity) {
    if (request_id == 0) {
        return 0;
    }
    obduck_ctl_CommandRequest& command = body_.command;
    command = obduck_ctl_CommandRequest_init_zero;
    command.sender_id.size = static_cast<pb_size_t>(sender_id.size());
    std::memcpy(command.sender_id.bytes, sender_id.data(), sender_id.size());
    command.request_id = request_id;
    // Sixteen bytes always, the zero wildcard included: an absent nonce is refused.
    command.boot_nonce.size = static_cast<pb_size_t>(boot_nonce.size());
    std::memcpy(command.boot_nonce.bytes, boot_nonce.data(), boot_nonce.size());
    command.which_command = obduck_ctl_CommandRequest_get_status_tag;
    return build_command(command, out, capacity);
}

std::size_t CtlClient::build_echo(uint32_t sequence, const uint8_t* payload,
                                  std::size_t payload_length, uint8_t* out, std::size_t capacity) {
    obduck_ctl_EchoRequest& echo = body_.echo;
    if (payload_length > sizeof(echo.payload.bytes) ||
        (payload == nullptr && payload_length != 0)) {
        return 0;
    }
    echo = obduck_ctl_EchoRequest_init_zero;
    echo.sequence = sequence;
    echo.payload.size = static_cast<pb_size_t>(payload_length);
    if (payload_length != 0) {
        std::memcpy(echo.payload.bytes, payload, payload_length);
    }
    return encode_envelope(envelope_, ECHO_REQUEST, false, obduck_ctl_EchoRequest_fields, &echo,
                           out, capacity);
}

AnswerStatus CtlClient::read_command_answer(const uint8_t* message, std::size_t length,
                                            pb_size_t command_tag, uint32_t request_id,
                                            CommandAnswer& answer_out) {
    answer_out = CommandAnswer();
    if (!decode_envelope(message, length, envelope_)) {
        return AnswerStatus::MALFORMED;
    }
    if (envelope_.msg_type == STATUS_REPORT) {
        if (command_tag != obduck_ctl_CommandRequest_get_status_tag) {
            return AnswerStatus::WRONG_TYPE;
        }
        if (!decode_body(envelope_, obduck_ctl_StatusReport_fields, &answer_out.report)) {
            return AnswerStatus::MALFORMED;
        }
        answer_out.type = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_STATUS_REPORT;
        return AnswerStatus::OK;
    }
    if (envelope_.msg_type == COMMAND_RESULT) {
        if (!decode_body(envelope_, obduck_ctl_CommandResult_fields, &answer_out.result)) {
            return AnswerStatus::MALFORMED;
        }
        if (answer_out.result.request_id != request_id) {
            return AnswerStatus::MISMATCH;
        }
        answer_out.type = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_RESULT;
        return AnswerStatus::OK;
    }
    return AnswerStatus::WRONG_TYPE;
}

AnswerStatus CtlClient::read_echo_answer(const uint8_t* message, std::size_t length,
                                         uint32_t sequence, obduck_ctl_EchoResponse& response_out) {
    response_out = obduck_ctl_EchoResponse_init_zero;
    if (!decode_envelope(message, length, envelope_)) {
        return AnswerStatus::MALFORMED;
    }
    if (envelope_.msg_type != ECHO_RESPONSE) {
        return AnswerStatus::WRONG_TYPE;
    }
    if (!decode_body(envelope_, obduck_ctl_EchoResponse_fields, &response_out)) {
        return AnswerStatus::MALFORMED;
    }
    return response_out.sequence == sequence ? AnswerStatus::OK : AnswerStatus::MISMATCH;
}

}  // namespace ctl_dispatch
}  // namespace obduck
