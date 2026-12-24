#pragma once

// The CtlEnvelope every ctl request and response travels in, over nanopb.
//
// Normative: docs/14-wire-format.md section "Message registry" and schema/control.proto. The
// envelope names the message it carries by `msg_type` and holds its encoding in `body`; this
// file decodes and encodes the two layers, and holds what the dispatcher and the client share:
// the bounds that tie the schema to the transport, and the detail codes a CommandResult
// carries.
//
// nanopb enforces every bound in schema/control.options. A bytes field over its max_size, a
// wrong wire type or a truncated varint fails decoding; an unknown field is skipped, which is
// the D-053 minor-version behaviour. Decoding allocates nothing: nanopb is built without
// PB_ENABLE_MALLOC.

#include "obduck/ctl_transport/ctl_transport.hpp"

#include "control.pb.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace ctl_dispatch {

// Schema growth that a five-fragment message cannot carry fails the build here, not on the air.
static_assert(obduck_ctl_CtlEnvelope_size <= ctl_transport::MAX_MESSAGE_BYTES,
              "the largest CtlEnvelope must fit one ctl message");

// Every message the dispatcher or the client puts in an envelope fits its body, so encoding one
// of them can fail only on the caller's capacity.
static_assert(sizeof(obduck_ctl_CtlEnvelope_body_t::bytes) >= obduck_ctl_EchoRequest_size &&
                  sizeof(obduck_ctl_CtlEnvelope_body_t::bytes) >= obduck_ctl_EchoResponse_size &&
                  sizeof(obduck_ctl_CtlEnvelope_body_t::bytes) >= obduck_ctl_CommandRequest_size &&
                  sizeof(obduck_ctl_CtlEnvelope_body_t::bytes) >= obduck_ctl_CommandResult_size &&
                  sizeof(obduck_ctl_CtlEnvelope_body_t::bytes) >= obduck_ctl_StatusReport_size,
              "CtlEnvelope.body must hold every message this component encodes");

// A StatusCode is a u32 on the wire; these are the codes this build knows (docs/17).
constexpr std::size_t STATUS_CODE_COUNT = _obduck_ctl_StatusCode_ARRAYSIZE;

// CommandResult.detail_code. The registry is usb_protocol::DetailCode's, pinned by
// schema/testvectors/usb_authority_v1.json, so one refusal reads the same over USB and over the
// radio. These are the values the dispatcher writes; its test checks each one against the
// vector. Logic may branch on a detail code; it never branches on human_detail.
enum class DetailCode : uint32_t {
    NONE = 0,
    // In MVP every command that changes Hub state is the Console's, over direct USB (D-048).
    LOCAL_USB_ONLY = 1,
    NOT_IMPLEMENTED_IN_THIS_BUILD = 4,
    MALFORMED_PAYLOAD = 6,
    // A 16-byte identifier of the wrong length, or one that names the wrong principal.
    INVALID_IDENTIFIER = 21,
    // A command this build does not know, or none at all.
    UNKNOWN_MESSAGE_TYPE = 22
};

// Decodes an envelope. False when it does not decode; `envelope_out` is then unspecified.
bool decode_envelope(const uint8_t* data, std::size_t length, obduck_ctl_CtlEnvelope& envelope_out);

// Decodes the envelope's body as the message `fields` describes, into `message_out`.
bool decode_body(const obduck_ctl_CtlEnvelope& envelope, const pb_msgdesc_t* fields,
                 void* message_out);

// Encodes `body`, a message `fields` describes, into `scratch.body`, then the envelope into
// `out`. Returns the envelope's length, or 0 when it does not fit `capacity`. `scratch` is the
// caller's because an envelope is over a kilobyte, too much for a task's stack.
std::size_t encode_envelope(obduck_ctl_CtlEnvelope& scratch, uint32_t msg_type, bool critical,
                            const pb_msgdesc_t* fields, const void* body, uint8_t* out,
                            std::size_t capacity);

}  // namespace ctl_dispatch
}  // namespace obduck
