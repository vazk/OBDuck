#pragma once

// The asking side of ctl_dispatch: building a request envelope, and reading what answers it.
//
// Normative: docs/14-wire-format.md section "Message registry" (D-075, D-077 rule 11). A
// request is put in a CtlEnvelope here and handed to CtlTransport::request(); the response the
// Completion carries is read back here. Reading checks that the answer's type fits the request
// before a byte of it is used:
//
//   GetStatus     StatusReport on success, CommandResult on a refusal (rule 11)
//   any command   CommandResult; it must carry the request's ID
//   EchoRequest   EchoResponse; it must carry the request's sequence
//
// Anything else is an answer to some other question, and is reported, never read as this one.
// Comparing an echo's payload with what was sent is the caller's job: the client keeps nothing
// between a request and its answer, so several may be open at once.
//
// Requests built here are never critical: GetStatus and echo are harmless reads (D-075).
//
// ALLOCATION. None. An envelope is over a kilobyte, so this object holds the scratch, about
// 2 KB, and a task's stack does not.

#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/ctl_dispatch/envelope.hpp"

#include "control.pb.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace ctl_dispatch {

enum class AnswerStatus : uint8_t {
    OK = 0,
    // The envelope, or the message it names, did not decode.
    MALFORMED = 1,
    // A message type that does not answer this request.
    WRONG_TYPE = 2,
    // The right type, answering another request: a CommandResult with another request ID, or
    // an EchoResponse with another sequence.
    MISMATCH = 3
};

const char* answer_status_name(AnswerStatus status);

// What answered a CommandRequest. `type` says which member holds it.
struct CommandAnswer {
    // CTL_MESSAGE_TYPE_STATUS_REPORT or CTL_MESSAGE_TYPE_COMMAND_RESULT once read.
    obduck_ctl_CtlMessageType type = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_UNSPECIFIED;
    obduck_ctl_StatusReport report = obduck_ctl_StatusReport_init_zero;
    obduck_ctl_CommandResult result = obduck_ctl_CommandResult_init_zero;

    bool is_report() const {
        return type == obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_STATUS_REPORT;
    }

    bool is_result() const {
        return type == obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_RESULT;
    }
};

class CtlClient {
public:
    CtlClient() = default;

    CtlClient(const CtlClient& other) = delete;
    CtlClient& operator=(const CtlClient& other) = delete;

    // Puts any CommandRequest in an envelope, as it is: a test or a bench builds a mutation
    // with this to prove it is refused. Returns the length, or 0 when it does not fit.
    std::size_t build_command(const obduck_ctl_CommandRequest& command, uint8_t* out,
                              std::size_t capacity);

    // A GetStatus from `sender_id`, this device's own ID, which rule 12 requires. `boot_nonce`
    // is the Hub's current one, or ZERO_BOOT_NONCE when it is not yet known. Returns the
    // length, or 0 when `request_id` is zero or the envelope does not fit.
    std::size_t build_get_status(const boot_identity::SenderId& sender_id, uint32_t request_id,
                                 const boot_identity::BootNonce& boot_nonce, uint8_t* out,
                                 std::size_t capacity);

    // An EchoRequest. Returns the length, or 0 when the payload is over 1024 bytes or the
    // envelope does not fit.
    std::size_t build_echo(uint32_t sequence, const uint8_t* payload, std::size_t payload_length,
                           uint8_t* out, std::size_t capacity);

    // Reads the answer to a CommandRequest whose oneof tag was `command_tag` (for GetStatus,
    // obduck_ctl_CommandRequest_get_status_tag) and whose ID was `request_id`. A StatusReport
    // fits only GetStatus; a CommandResult fits any command and must carry `request_id`.
    AnswerStatus read_command_answer(const uint8_t* message, std::size_t length,
                                     pb_size_t command_tag, uint32_t request_id,
                                     CommandAnswer& answer_out);

    AnswerStatus read_get_status_answer(const uint8_t* message, std::size_t length,
                                        uint32_t request_id, CommandAnswer& answer_out) {
        return read_command_answer(message, length, obduck_ctl_CommandRequest_get_status_tag,
                                   request_id, answer_out);
    }

    // Reads the answer to an EchoRequest that carried `sequence`.
    AnswerStatus read_echo_answer(const uint8_t* message, std::size_t length, uint32_t sequence,
                                  obduck_ctl_EchoResponse& response_out);

private:
    union Body {
        obduck_ctl_EchoRequest echo;
        obduck_ctl_CommandRequest command;
    };

    obduck_ctl_CtlEnvelope envelope_ = obduck_ctl_CtlEnvelope_init_zero;
    Body body_ = {};
};

}  // namespace ctl_dispatch
}  // namespace obduck
