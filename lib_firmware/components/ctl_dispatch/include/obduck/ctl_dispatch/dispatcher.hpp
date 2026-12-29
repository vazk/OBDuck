#pragma once

// The ctl dispatcher: what an opening message means, whether this device answers it, and the
// answer.
//
// Normative: docs/14-wire-format.md section "Message registry" (D-075, D-077 rules 11 to 14,
// D-079 rule 6), with D-048 and D-064. ctl_transport hands up a whole request from a peer whose
// pair key it proved. Proving the key proves who the peer is, not what it may do (invariant 6):
// deciding that is here.
//
// IN THIS ORDER. Nothing is read before the step that vouches for it.
//
//   1. The envelope decodes, or the stream closes MALFORMED.
//   2. CRITICAL on the OPEN equals CtlEnvelope.critical, or MALFORMED (rule 13).
//   3. A type this device does not handle closes UNSUPPORTED, or UNSUPPORTED_CRITICAL when it
//      is critical, and is not acted on. Every device handles EchoRequest; only a command
//      target, the Hub, handles CommandRequest. Every other value, responses included, is a
//      type no device handles as a request.
//   4. The message the envelope names decodes, or MALFORMED. Nothing in a message that does
//      not decode is trusted, not even a request ID to answer under, so this is a close and
//      not a CommandResult. A 16-byte field sent longer than 16 fails here, on nanopb's bound.
//   5. EchoRequest: a token from the peer's bucket, or RATE_LIMITED; then EchoResponse.
//      CommandRequest: the checks below, then StatusReport or CommandResult.
//
// A COMMAND IS ANSWERED, NEVER CLOSED. An application refusal is a CommandResult whose status
// says why (rule 11), so one operation keeps one result vocabulary on USB and radio. The status
// codes are docs/17's; the detail codes are usb_protocol's registry (envelope.hpp). In order:
//
//   sender_id not 16 bytes, or not the peer's   PERMISSION_DENIED  INVALID_IDENTIFIER       r. 12
//   no command set                              UNSUPPORTED        UNKNOWN_MESSAGE_TYPE
//   any command but the two reads               PERMISSION_DENIED  LOCAL_USB_ONLY          D-048
//   get_log_status                              UNSUPPORTED        NOT_IMPLEMENTED_IN_THIS_BUILD
//   request_id zero                             INVALID_ARGUMENT   MALFORMED_PAYLOAD
//   boot_nonce not 16 bytes                     INVALID_ARGUMENT   INVALID_IDENTIFIER
//   boot_nonce neither zero nor this boot's     WRONG_STATE        NONE
//   the target has no boot identity             INTERNAL_ERROR     NONE
//   get_status otherwise                        StatusReport
//
// Why in that order:
//
//   * The sender first. A field the sender writes never names a principal other than the one
//     the pair key proves (rule 12), and nothing else in a request is read for a sender who is
//     not who it says. A short sender ID is refused by its length before any comparison: the
//     decoder leaves the missing bytes zero, so a comparison alone would accept fifteen bytes
//     of a device ID that ends in a zero byte.
//   * An unset command is refused, never treated as nothing to do: a command number from a
//     newer schema is skipped by the decoder and leaves the oneof unset (control.proto).
//   * Permission from the command alone, before the request ID or the nonce is read. Every
//     mutation from a radio peer is refused exactly PERMISSION_DENIED, even with a valid sender,
//     request ID, nonce and pair key (D-048), and the refusal cannot depend on the rest of a
//     message the peer was never allowed to send, as usb_protocol's dispatcher decides it. A
//     mutation never reaches CommandTarget, so permission stays apart from its nonce and cache
//     rules, and the refusal records nothing and changes nothing. Only the reads are named;
//     every other command, including one added to control.proto without a line here, is a
//     mutation, so a schema change cannot open one to the radio by omission.
//   * The field checks before the field is used. A boot_nonce shorter than 16 bytes is refused,
//     never padded: copied into a zeroed array it would become the all-zero GetStatus wildcard.
//   * Then CommandTarget, for GetStatus only, with the zero nonce allowed (D-045). A stale
//     nonce is WRONG_STATE: the asker's idea of this boot is out of date, and a GetStatus with
//     the zero nonce brings it back. A target with no boot identity has no nonce to report.
//
// A refusal reports no state: its state_revision is 0. GetStatus is how a peer reads it.
//
// ECHO (D-075). The request's sequence and payload come back byte for byte. Each peer has a
// bucket of 10 tokens, one back per 100 ms (D-079 rule 6), keyed by logical address in a table
// as large as radio_session's peer table; a peer starts full. An echo that finds no token
// closes RATE_LIMITED (rule 14). Over the radio the transport's open bound, 8 streams per peer in
// any 2 s (D-109), is tighter, so a peer reaches this bucket only through a transport that
// does not keep it; the bucket stays as the dispatcher's own guard. A critical echo is
// answered like any other: CRITICAL changes
// only what a receiver that does not know the type does, and D-075's "never critical" is a
// rule for senders.
//
// TIME is Request::now_us, the transport's clock, so a test drives the bucket exactly.
//
// ALLOCATION. None. The decoded request and the response's message live in this object, about
// 3 KB, because the largest of them is over a kilobyte and a task's stack is not the place.
//
// THREADS. One task: the transport's. CommandTarget is reached only through evaluate() for
// GetStatus, which reads the boot identity and never the result cache.

#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/ctl_dispatch/envelope.hpp"
#include "obduck/ctl_transport/ctl_transport.hpp"
#include "obduck/radio_session/radio_session.hpp"

#include "control.pb.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace ctl_dispatch {

// D-079 rule 6.
constexpr uint32_t ECHO_BUCKET_TOKENS = 10;
constexpr uint64_t ECHO_REFILL_US = 100000;

// The Hub's state, as GetStatus reports it. The firmware implements it.
class StatusProvider {
public:
    StatusProvider() = default;
    virtual ~StatusProvider() = default;

    StatusProvider(const StatusProvider& other) = delete;
    StatusProvider& operator=(const StatusProvider& other) = delete;

    // Fills `report`, which arrives zeroed. The dispatcher then writes boot_nonce from the
    // CommandTarget the request was checked against, so the report cannot name another boot.
    virtual void fill_status(obduck_ctl_StatusReport& report) = 0;
};

struct DispatchCounters {
    uint32_t requests = 0;
    // The envelope, or the message it names, did not decode: closed MALFORMED.
    uint32_t malformed = 0;
    // CRITICAL disagreed with CtlEnvelope.critical: closed MALFORMED (rule 13).
    uint32_t critical_mismatches = 0;
    uint32_t unsupported = 0;
    uint32_t unsupported_critical = 0;
    uint32_t echoes = 0;
    uint32_t echoes_rate_limited = 0;
    uint32_t status_reports = 0;
    // CommandResults sent, by StatusCode.
    uint32_t command_results[STATUS_CODE_COUNT] = {};
    // No peer, or a response that would not encode: closed INTERNAL_ERROR.
    uint32_t internal_errors = 0;

    uint32_t results_with(obduck_ctl_StatusCode status) const {
        const std::size_t index = static_cast<std::size_t>(status);
        return index < STATUS_CODE_COUNT ? command_results[index] : 0;
    }
};

class CtlDispatcher : public ctl_transport::Responder {
public:
    // A device that is not a command target, such as a Gauge: it answers EchoRequest and closes
    // CommandRequest UNSUPPORTED, as it closes any type it does not handle.
    CtlDispatcher() = default;

    // The Hub: CommandRequest too, gated by `target` and answered from `status`.
    CtlDispatcher(boot_identity::CommandTarget& target, StatusProvider& status)
        : target_(&target), status_(&status) {
    }

    void on_request(const ctl_transport::Request& request, ctl_transport::Reply& reply) override;

    bool handles_commands() const {
        return target_ != nullptr && status_ != nullptr;
    }

    const DispatchCounters& counters() const {
        return counters_;
    }

    void reset_counters() {
        counters_ = DispatchCounters();
    }

private:
    struct EchoBucket {
        bool in_use = false;
        uint8_t peer_address = 0;
        uint32_t tokens = 0;
        uint64_t refilled_at_us = 0;
    };

    // The decoded request's message. One request at a time.
    union Incoming {
        obduck_ctl_EchoRequest echo;
        obduck_ctl_CommandRequest command;
    };

    // The response's message, before it is put in the envelope.
    union Outgoing {
        obduck_ctl_EchoResponse echo;
        obduck_ctl_CommandResult result;
        obduck_ctl_StatusReport report;
    };

    void answer_echo(const ctl_transport::Request& request, ctl_transport::Reply& reply);
    void answer_command(const ctl_transport::Request& request, ctl_transport::Reply& reply);
    void answer_result(uint32_t request_id, obduck_ctl_StatusCode status, DetailCode detail,
                       ctl_transport::Reply& reply);
    void respond(uint32_t msg_type, const pb_msgdesc_t* fields, const void* body,
                 ctl_transport::Reply& reply);
    void refuse(ctl_transport::CloseCode code, uint32_t& counter, ctl_transport::Reply& reply);
    bool take_echo_token(uint8_t peer_address, uint64_t now_us);

    boot_identity::CommandTarget* target_ = nullptr;
    StatusProvider* status_ = nullptr;
    EchoBucket buckets_[radio_session::MAX_CTL_PEERS];
    DispatchCounters counters_;

    obduck_ctl_CtlEnvelope envelope_ = obduck_ctl_CtlEnvelope_init_zero;
    Incoming incoming_ = {};
    Outgoing outgoing_ = {};
};

}  // namespace ctl_dispatch
}  // namespace obduck
