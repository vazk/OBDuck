#include "obduck/ctl_dispatch/envelope.hpp"

#include "pb_decode.h"
#include "pb_encode.h"

namespace obduck {
namespace ctl_dispatch {
namespace {

// nanopb wants a valid pointer even for zero bytes.
const uint8_t EMPTY_INPUT[1] = {0};

bool decode_bytes(const uint8_t* data, std::size_t length, const pb_msgdesc_t* fields,
                  void* message_out) {
    if (data == nullptr && length != 0) {
        return false;
    }
    pb_istream_t stream = pb_istream_from_buffer(data == nullptr ? EMPTY_INPUT : data, length);
    return pb_decode(&stream, fields, message_out);
}

}  // namespace

bool decode_envelope(const uint8_t* data, std::size_t length,
                     obduck_ctl_CtlEnvelope& envelope_out) {
    return decode_bytes(data, length, obduck_ctl_CtlEnvelope_fields, &envelope_out);
}

bool decode_body(const obduck_ctl_CtlEnvelope& envelope, const pb_msgdesc_t* fields,
                 void* message_out) {
    return decode_bytes(envelope.body.bytes, envelope.body.size, fields, message_out);
}

std::size_t encode_envelope(obduck_ctl_CtlEnvelope& scratch, uint32_t msg_type, bool critical,
                            const pb_msgdesc_t* fields, const void* body, uint8_t* out,
                            std::size_t capacity) {
    if (out == nullptr || fields == nullptr || body == nullptr) {
        return 0;
    }
    scratch = obduck_ctl_CtlEnvelope_init_zero;
    scratch.msg_type = msg_type;
    scratch.critical = critical;

    pb_ostream_t body_stream =
        pb_ostream_from_buffer(scratch.body.bytes, sizeof(scratch.body.bytes));
    if (!pb_encode(&body_stream, fields, body)) {
        return 0;
    }
    scratch.body.size = static_cast<pb_size_t>(body_stream.bytes_written);

    pb_ostream_t stream = pb_ostream_from_buffer(out, capacity);
    if (!pb_encode(&stream, obduck_ctl_CtlEnvelope_fields, &scratch)) {
        return 0;
    }
    return stream.bytes_written;
}

}  // namespace ctl_dispatch
}  // namespace obduck
