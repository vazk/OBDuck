#include "obduck/ctl_dispatch/dispatcher.hpp"

#include <cstring>

namespace obduck {
namespace ctl_dispatch {
namespace {

using ctl_transport::CloseCode;

constexpr uint32_t COMMAND_REQUEST = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_REQUEST;
constexpr uint32_t COMMAND_RESULT = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_RESULT;
constexpr uint32_t STATUS_REPORT = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_STATUS_REPORT;
constexpr uint32_t ECHO_REQUEST = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_ECHO_REQUEST;
constexpr uint32_t ECHO_RESPONSE = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_ECHO_RESPONSE;

static_assert(boot_identity::SENDER_ID_BYTES ==
                  sizeof(obduck_ctl_CommandRequest_sender_id_t::bytes),
              "CommandRequest.sender_id is a 16-byte device ID");
static_assert(boot_identity::BOOT_NONCE_BYTES ==
                  sizeof(obduck_ctl_CommandRequest_boot_nonce_t::bytes),
              "CommandRequest.boot_nonce is a 16-byte boot nonce");
static_assert(boot_identity::BOOT_NONCE_BYTES ==
                  sizeof(obduck_ctl_StatusReport_boot_nonce_t::bytes),
              "StatusReport.boot_nonce is a 16-byte boot nonce");
static_assert(boot_identity::SENDER_ID_BYTES == pair_keys::DEVICE_ID_BYTES,
              "rule 12 compares a sender ID with a device ID");

}  // namespace

void CtlDispatcher::on_request(const ctl_transport::Request& request, ctl_transport::Reply& reply) {
    counters_.requests = counters_.requests + 1;
    // The transport always names the peer it authenticated; without one nothing can be checked.
    if (request.peer == nullptr) {
        refuse(CloseCode::INTERNAL_ERROR, counters_.internal_errors, reply);
        return;
    }

    if (!decode_envelope(request.message, request.length, envelope_)) {
        refuse(CloseCode::MALFORMED, counters_.malformed, reply);
        return;
    }

    // Rule 13: the transport read the flag and this reads the field, and they must agree.
    if (envelope_.critical != request.critical) {
        refuse(CloseCode::MALFORMED, counters_.critical_mismatches, reply);
        return;
    }

    if (envelope_.msg_type == ECHO_REQUEST) {
        answer_echo(request, reply);
        return;
    }
    if (envelope_.msg_type == COMMAND_REQUEST && handles_commands()) {
        answer_command(request, reply);
        return;
    }

    // A type this device does not handle is not acted on, and the close says whether the
    // sender marked it as one that must not be ignored.
    if (envelope_.critical) {
        refuse(CloseCode::UNSUPPORTED_CRITICAL, counters_.unsupported_critical, reply);
    } else {
        refuse(CloseCode::UNSUPPORTED, counters_.unsupported, reply);
    }
}

void CtlDispatcher::answer_echo(const ctl_transport::Request& request,
                                ctl_transport::Reply& reply) {
    obduck_ctl_EchoRequest& echo = incoming_.echo;
    if (!decode_body(envelope_, obduck_ctl_EchoRequest_fields, &echo)) {
        refuse(CloseCode::MALFORMED, counters_.malformed, reply);
        return;
    }
    if (!take_echo_token(request.peer->logical_address, request.now_us)) {
        refuse(CloseCode::RATE_LIMITED, counters_.echoes_rate_limited, reply);
        return;
    }

    obduck_ctl_EchoResponse& response = outgoing_.echo;
    response = obduck_ctl_EchoResponse_init_zero;
    response.sequence = echo.sequence;
    response.payload.size = echo.payload.size;
    std::memcpy(response.payload.bytes, echo.payload.bytes, echo.payload.size);
    counters_.echoes = counters_.echoes + 1;
    respond(ECHO_RESPONSE, obduck_ctl_EchoResponse_fields, &response, reply);
}

void CtlDispatcher::answer_command(const ctl_transport::Request& request,
                                   ctl_transport::Reply& reply) {
    obduck_ctl_CommandRequest& command = incoming_.command;
    if (!decode_body(envelope_, obduck_ctl_CommandRequest_fields, &command)) {
        refuse(CloseCode::MALFORMED, counters_.malformed, reply);
        return;
    }
    const uint32_t request_id = command.request_id;

    // Rule 12. A device ID is a public roster value, not a secret, so a plain comparison will do.
    if (command.sender_id.size != boot_identity::SENDER_ID_BYTES ||
        std::memcmp(command.sender_id.bytes, request.peer->device_id.data(),
                    boot_identity::SENDER_ID_BYTES) != 0) {
        answer_result(request_id, obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                      DetailCode::INVALID_IDENTIFIER, reply);
        return;
    }

    // Permission, from the command alone. The two reads are named; everything else mutates.
    switch (command.which_command) {
        case 0:
            answer_result(request_id, obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED,
                          DetailCode::UNKNOWN_MESSAGE_TYPE, reply);
            return;
        case obduck_ctl_CommandRequest_get_status_tag:
            break;
        case obduck_ctl_CommandRequest_get_log_status_tag:
            answer_result(request_id, obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED,
                          DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD, reply);
            return;
        default:
            // D-048: no radio peer changes Hub state in MVP, whatever else the request carries.
            answer_result(request_id, obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED,
                          DetailCode::LOCAL_USB_ONLY, reply);
            return;
    }

    if (request_id == 0) {
        answer_result(request_id, obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                      DetailCode::MALFORMED_PAYLOAD, reply);
        return;
    }
    // Never padded: a short nonce in a zeroed array would be the GetStatus wildcard.
    if (command.boot_nonce.size != boot_identity::BOOT_NONCE_BYTES) {
        answer_result(request_id, obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                      DetailCode::INVALID_IDENTIFIER, reply);
        return;
    }

    boot_identity::SenderId sender_id = {};
    std::memcpy(sender_id.data(), command.sender_id.bytes, sender_id.size());
    boot_identity::BootNonce boot_nonce = {};
    std::memcpy(boot_nonce.data(), command.boot_nonce.bytes, boot_nonce.size());
    boot_identity::CommandResult cached;
    const boot_identity::CommandVerdict verdict =
        target_->evaluate(boot_identity::CommandClass::GET_STATUS, sender_id, boot_nonce,
                          request_id, cached);
    // Accepted only by name, so a verdict this code does not list is refused, not answered.
    bool accepted = false;
    switch (verdict) {
        case boot_identity::CommandVerdict::ACCEPT_AND_EXECUTE:
        case boot_identity::CommandVerdict::ACCEPT_CACHED_RESULT:
            accepted = true;
            break;
        case boot_identity::CommandVerdict::REJECT_STALE_BOOT_NONCE:
        case boot_identity::CommandVerdict::REJECT_ZERO_NONCE:
            answer_result(request_id, obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE,
                          DetailCode::NONE, reply);
            return;
        case boot_identity::CommandVerdict::REJECT_TARGET_FAULT:
            break;
    }
    if (!accepted) {
        answer_result(request_id, obduck_ctl_StatusCode_STATUS_CODE_INTERNAL_ERROR,
                      DetailCode::NONE, reply);
        return;
    }

    obduck_ctl_StatusReport& report = outgoing_.report;
    report = obduck_ctl_StatusReport_init_zero;
    status_->fill_status(report);
    // The nonce the request was just checked against, whatever the provider wrote.
    report.boot_nonce.size = boot_identity::BOOT_NONCE_BYTES;
    std::memcpy(report.boot_nonce.bytes, target_->boot_nonce().data(),
                boot_identity::BOOT_NONCE_BYTES);
    counters_.status_reports = counters_.status_reports + 1;
    respond(STATUS_REPORT, obduck_ctl_StatusReport_fields, &report, reply);
}

void CtlDispatcher::answer_result(uint32_t request_id, obduck_ctl_StatusCode status,
                                  DetailCode detail, ctl_transport::Reply& reply) {
    obduck_ctl_CommandResult& result = outgoing_.result;
    result = obduck_ctl_CommandResult_init_zero;
    result.request_id = request_id;
    result.status = status;
    result.detail_code = static_cast<uint32_t>(detail);
    // A refusal reports no state: state_revision stays 0.
    const std::size_t index = static_cast<std::size_t>(status);
    if (index < STATUS_CODE_COUNT) {
        counters_.command_results[index] = counters_.command_results[index] + 1;
    }
    respond(COMMAND_RESULT, obduck_ctl_CommandResult_fields, &result, reply);
}

void CtlDispatcher::respond(uint32_t msg_type, const pb_msgdesc_t* fields, const void* body,
                            ctl_transport::Reply& reply) {
    // A response is never critical: the flag exists only on an OPEN.
    const std::size_t length =
        encode_envelope(envelope_, msg_type, false, fields, body, reply.buffer(), reply.capacity());
    if (length == 0) {
        refuse(CloseCode::INTERNAL_ERROR, counters_.internal_errors, reply);
        return;
    }
    reply.respond(length);
}

void CtlDispatcher::refuse(CloseCode code, uint32_t& counter, ctl_transport::Reply& reply) {
    counter = counter + 1;
    reply.refuse(code);
}

bool CtlDispatcher::take_echo_token(uint8_t peer_address, uint64_t now_us) {
    EchoBucket* bucket = nullptr;
    EchoBucket* free_bucket = nullptr;
    for (EchoBucket& candidate : buckets_) {
        if (candidate.in_use && candidate.peer_address == peer_address) {
            bucket = &candidate;
            break;
        }
        if (!candidate.in_use && free_bucket == nullptr) {
            free_bucket = &candidate;
        }
    }

    if (bucket == nullptr) {
        // A table full of other peers is a backstop: radio_session never holds more peers than
        // this table, and refusing an echo is always safe.
        if (free_bucket == nullptr) {
            return false;
        }
        bucket = free_bucket;
        bucket->in_use = true;
        bucket->peer_address = peer_address;
        bucket->tokens = ECHO_BUCKET_TOKENS;
        bucket->refilled_at_us = now_us;
    } else if (now_us > bucket->refilled_at_us) {
        // One token per whole 100 ms since the last refill. A full bucket banks nothing, so the
        // clock restarts when it fills; otherwise the part of a period not yet earned carries.
        const uint64_t earned = (now_us - bucket->refilled_at_us) / ECHO_REFILL_US;
        if (earned >= ECHO_BUCKET_TOKENS - bucket->tokens) {
            bucket->tokens = ECHO_BUCKET_TOKENS;
            bucket->refilled_at_us = now_us;
        } else if (earned != 0) {
            bucket->tokens = bucket->tokens + static_cast<uint32_t>(earned);
            bucket->refilled_at_us = bucket->refilled_at_us + earned * ECHO_REFILL_US;
        }
    }

    if (bucket->tokens == 0) {
        return false;
    }
    bucket->tokens = bucket->tokens - 1;
    return true;
}

}  // namespace ctl_dispatch
}  // namespace obduck
