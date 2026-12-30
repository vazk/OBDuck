#include "obduck/e2e_envelope/envelope.hpp"

#include "pb_decode.h"
#include "pb_encode.h"

#include <cstring>

namespace obduck {
namespace e2e_envelope {
namespace {

constexpr std::size_t OFFSET_MAGIC = 0;
constexpr std::size_t OFFSET_MAJOR = 1;
constexpr std::size_t OFFSET_MINOR = 2;
constexpr std::size_t OFFSET_PURPOSE = 3;
constexpr std::size_t OFFSET_DIRECTION = 4;
constexpr std::size_t OFFSET_KIND = 5;
constexpr std::size_t OFFSET_BODY_LENGTH = 6;
constexpr std::size_t OFFSET_PROJECT_ID = 8;
constexpr std::size_t OFFSET_TARGET_ID = 24;
constexpr std::size_t OFFSET_NONCE = 40;

static_assert(OFFSET_NONCE + crypto::AEAD_NONCE_BYTES == HEADER_BYTES,
              "the nonce ends the 52-byte header");

// nanopb wants a valid pointer even for zero bytes.
const uint8_t EMPTY_INPUT[1] = {0};

Outcome refusal(obduck_ctl_StatusCode status, DetailCode detail) {
    Outcome outcome;
    outcome.status = status;
    outcome.detail = detail;
    return outcome;
}

}  // namespace

void write_header(const Header& header, uint8_t* out) {
    out[OFFSET_MAGIC] = header.magic;
    out[OFFSET_MAJOR] = header.major;
    out[OFFSET_MINOR] = header.minor;
    out[OFFSET_PURPOSE] = header.purpose;
    out[OFFSET_DIRECTION] = header.direction;
    out[OFFSET_KIND] = header.kind;
    out[OFFSET_BODY_LENGTH] = static_cast<uint8_t>(header.body_length & 0xFF);
    out[OFFSET_BODY_LENGTH + 1] = static_cast<uint8_t>(header.body_length >> 8);
    std::memcpy(out + OFFSET_PROJECT_ID, header.project_id.data(), ID_BYTES);
    std::memcpy(out + OFFSET_TARGET_ID, header.target_id.data(), ID_BYTES);
    std::memcpy(out + OFFSET_NONCE, header.nonce.data(), crypto::AEAD_NONCE_BYTES);
}

void read_header(const uint8_t* data, Header& header_out) {
    header_out.magic = data[OFFSET_MAGIC];
    header_out.major = data[OFFSET_MAJOR];
    header_out.minor = data[OFFSET_MINOR];
    header_out.purpose = data[OFFSET_PURPOSE];
    header_out.direction = data[OFFSET_DIRECTION];
    header_out.kind = data[OFFSET_KIND];
    header_out.body_length = static_cast<uint16_t>(
        data[OFFSET_BODY_LENGTH] | (static_cast<uint16_t>(data[OFFSET_BODY_LENGTH + 1]) << 8));
    std::memcpy(header_out.project_id.data(), data + OFFSET_PROJECT_ID, ID_BYTES);
    std::memcpy(header_out.target_id.data(), data + OFFSET_TARGET_ID, ID_BYTES);
    std::memcpy(header_out.nonce.data(), data + OFFSET_NONCE, crypto::AEAD_NONCE_BYTES);
}

std::size_t seal(const crypto::AeadKey& key, const Header& header, const uint8_t* body,
                 std::size_t body_length, uint8_t* out, std::size_t capacity) {
    if (out == nullptr || (body == nullptr && body_length != 0) || body_length > MAX_BODY_BYTES) {
        return 0;
    }
    const std::size_t length = MIN_ENVELOPE_BYTES + body_length;
    if (capacity < length) {
        return 0;
    }

    Header sealed = header;
    sealed.body_length = static_cast<uint16_t>(body_length);
    write_header(sealed, out);
    // The whole header is the AAD, so no byte of it can change without the tag failing.
    if (!crypto::aead_seal(key, sealed.nonce, out, HEADER_BYTES, body, body_length,
                           out + HEADER_BYTES, out + HEADER_BYTES + body_length)) {
        crypto::secure_zero(out, length);
        return 0;
    }
    return length;
}

bool open(const crypto::AeadKey& key, const uint8_t* envelope, std::size_t length,
          uint8_t* body_out, std::size_t& body_length_out) {
    body_length_out = 0;
    if (envelope == nullptr || body_out == nullptr || length < MIN_ENVELOPE_BYTES) {
        return false;
    }
    Header header;
    read_header(envelope, header);
    if (header.body_length > MAX_BODY_BYTES ||
        length != MIN_ENVELOPE_BYTES + static_cast<std::size_t>(header.body_length)) {
        return false;
    }
    const uint8_t* ciphertext = envelope + HEADER_BYTES;
    const uint8_t* tag = ciphertext + header.body_length;
    if (!crypto::aead_open(key, header.nonce, envelope, HEADER_BYTES, ciphertext,
                           header.body_length, tag, body_out)) {
        return false;
    }
    body_length_out = header.body_length;
    return true;
}

bool check_before_open(const uint8_t* data, std::size_t length, const Id& project_id,
                       const Id& target_id, RequestFilter serves, Header& header_out,
                       Outcome& refusal_out) {
    // 1. Long enough to hold a header and a tag, and an envelope at all.
    if (data == nullptr || length < MIN_ENVELOPE_BYTES || data[OFFSET_MAGIC] != MAGIC) {
        refusal_out = refusal(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                              DetailCode::MALFORMED_PAYLOAD);
        return false;
    }
    read_header(data, header_out);

    // 2. A major this build does not speak.
    if (header_out.major != MAJOR) {
        refusal_out =
            refusal(obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED_MAJOR, DetailCode::NONE);
        return false;
    }

    // 3. The declared length is the length that arrived, and within the bound.
    if (header_out.body_length > MAX_BODY_BYTES ||
        length != MIN_ENVELOPE_BYTES + static_cast<std::size_t>(header_out.body_length)) {
        refusal_out = refusal(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                              DetailCode::MALFORMED_PAYLOAD);
        return false;
    }

    // 4. For this target. Both IDs are public routing values, so a plain comparison will do.
    if (std::memcmp(header_out.project_id.data(), project_id.data(), ID_BYTES) != 0 ||
        std::memcmp(header_out.target_id.data(), target_id.data(), ID_BYTES) != 0) {
        refusal_out =
            refusal(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT, DetailCode::WRONG_TARGET);
        return false;
    }

    // 5. A request, never an answer reflected back at the target.
    if (header_out.direction != static_cast<uint8_t>(Direction::CONSOLE_TO_TARGET)) {
        refusal_out = refusal(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT,
                              DetailCode::MALFORMED_PAYLOAD);
        return false;
    }

    // 6. A purpose and a request kind this target serves.
    if (serves == nullptr || !serves(header_out.purpose, header_out.kind)) {
        refusal_out = refusal(obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED,
                              DetailCode::UNKNOWN_MESSAGE_TYPE);
        return false;
    }
    return true;
}

bool answer_plain(const Outcome& refusal_outcome, Answer& answer_out) {
    answer_out.clear();
    obduck_ctl_CommandResult result = obduck_ctl_CommandResult_init_zero;
    result.request_id = 0;
    result.status = refusal_outcome.status;
    result.detail_code = static_cast<uint32_t>(refusal_outcome.detail);
    result.state_revision = 0;

    std::size_t encoded = 0;
    if (!encode_body(obduck_ctl_CommandResult_fields, &result, answer_out.bytes,
                     sizeof(answer_out.bytes), encoded)) {
        return false;
    }
    answer_out.kind = AnswerKind::PLAIN_RESULT;
    answer_out.outcome = refusal_outcome;
    answer_out.length = encoded;
    return true;
}

bool encode_body(const pb_msgdesc_t* fields, const void* message, uint8_t* out,
                 std::size_t capacity, std::size_t& encoded_out) {
    encoded_out = 0;
    if (fields == nullptr || message == nullptr || out == nullptr) {
        return false;
    }
    pb_ostream_t stream = pb_ostream_from_buffer(out, capacity);
    if (!pb_encode(&stream, fields, message)) {
        return false;
    }
    encoded_out = stream.bytes_written;
    return true;
}

bool decode_body(const pb_msgdesc_t* fields, const uint8_t* body, std::size_t length,
                 void* message_out) {
    if (fields == nullptr || message_out == nullptr || (body == nullptr && length != 0)) {
        return false;
    }
    pb_istream_t stream = pb_istream_from_buffer(body == nullptr ? EMPTY_INPUT : body, length);
    return pb_decode(&stream, fields, message_out);
}

bool seal_answer(const crypto::AeadKey& key, Purpose purpose, uint8_t kind, const Id& project_id,
                 const Id& target_id, const pb_msgdesc_t* fields, const void* message,
                 RandomSource& random, uint8_t* scratch, const Outcome& outcome,
                 Answer& answer_out) {
    answer_out.clear();
    std::size_t body_length = 0;
    if (!encode_body(fields, message, scratch, MAX_BODY_BYTES, body_length)) {
        return false;
    }

    Header header;
    header.purpose = static_cast<uint8_t>(purpose);
    header.direction = static_cast<uint8_t>(Direction::TARGET_TO_CONSOLE);
    header.kind = kind;
    header.project_id = project_id;
    header.target_id = target_id;
    // "A sender whose random source fails sends nothing."
    if (!random.fill(header.nonce.data(), header.nonce.size())) {
        crypto::secure_zero(scratch, body_length);
        return false;
    }

    const std::size_t length =
        seal(key, header, scratch, body_length, answer_out.bytes, sizeof(answer_out.bytes));
    // The plaintext does not outlive the seal.
    crypto::secure_zero(scratch, body_length);
    if (length == 0) {
        return false;
    }
    answer_out.kind = AnswerKind::SEALED;
    answer_out.outcome = outcome;
    answer_out.length = length;
    return true;
}

bool equals_id(const uint8_t* field, std::size_t field_length, const uint8_t* expected) {
    if (field == nullptr || expected == nullptr || field_length != ID_BYTES) {
        return false;
    }
    return crypto::constant_time_equal(field, expected, ID_BYTES);
}

bool is_all_zero(const uint8_t* data, std::size_t length) {
    uint8_t accumulated = 0;
    for (std::size_t index = 0; index < length; index = index + 1) {
        accumulated = static_cast<uint8_t>(accumulated | data[index]);
    }
    return accumulated == 0;
}

}  // namespace e2e_envelope
}  // namespace obduck
