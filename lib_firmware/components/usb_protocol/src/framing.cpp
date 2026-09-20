#include "obduck/usb_protocol/framing.hpp"

#include "obduck/usb_protocol/message_types.hpp"

namespace obduck {
namespace usb_protocol {
namespace {

void write_u16_le(uint8_t* out, uint16_t value) {
    out[0] = static_cast<uint8_t>(value & 0xff);
    out[1] = static_cast<uint8_t>((value >> 8) & 0xff);
}

void write_u32_le(uint8_t* out, uint32_t value) {
    out[0] = static_cast<uint8_t>(value & 0xff);
    out[1] = static_cast<uint8_t>((value >> 8) & 0xff);
    out[2] = static_cast<uint8_t>((value >> 16) & 0xff);
    out[3] = static_cast<uint8_t>((value >> 24) & 0xff);
}

uint16_t read_u16_le(const uint8_t* data) {
    return static_cast<uint16_t>(static_cast<uint16_t>(data[0]) |
                                 (static_cast<uint16_t>(data[1]) << 8));
}

uint32_t read_u32_le(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

// Records only the first failure, so the reported error is the earliest check in the
// specified order even when a record fails several.
void set_error(RecordError& slot, RecordError error) {
    if (slot == RecordError::NONE) {
        slot = error;
    }
}

}  // namespace

void write_header(const UsbHeader& header, uint8_t* out) {
    out[0] = header.magic_0;
    out[1] = header.magic_1;
    out[2] = header.major;
    out[3] = header.minor;
    write_u16_le(out + 4, header.message_type);
    write_u16_le(out + 6, header.flags);
    write_u32_le(out + 8, header.request_id);
    write_u32_le(out + 12, header.payload_length);
}

UsbHeader read_header(const uint8_t* record) {
    UsbHeader header;
    header.magic_0 = record[0];
    header.magic_1 = record[1];
    header.major = record[2];
    header.minor = record[3];
    header.message_type = read_u16_le(record + 4);
    header.flags = read_u16_le(record + 6);
    header.request_id = read_u32_le(record + 8);
    header.payload_length = read_u32_le(record + 12);
    return header;
}

uint16_t crc16_ccitt_false(const uint8_t* data, std::size_t length) {
    uint16_t crc = 0xffff;
    for (std::size_t index = 0; index < length; ++index) {
        crc ^= static_cast<uint16_t>(static_cast<uint16_t>(data[index]) << 8);
        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x8000) != 0) {
                crc = static_cast<uint16_t>(static_cast<uint16_t>(crc << 1) ^ 0x1021);
            } else {
                crc = static_cast<uint16_t>(crc << 1);
            }
        }
    }
    return crc;
}

std::size_t cobs_encode(const uint8_t* input, std::size_t input_length, uint8_t* output,
                        std::size_t output_capacity) {
    if (output == nullptr || (input == nullptr && input_length != 0)) {
        return 0;
    }

    if (output_capacity < 1) {
        return 0;
    }

    std::size_t read_index = 0;
    std::size_t code_index = 0;   // the reserved code byte for the block being built
    std::size_t write_index = 1;  // output[0] is that first code byte
    uint8_t code = 1;

    while (read_index < input_length) {
        const uint8_t byte = input[read_index];
        ++read_index;
        if (byte == 0) {
            output[code_index] = code;
            code = 1;
            if (write_index >= output_capacity) {
                return 0;
            }
            code_index = write_index;
            ++write_index;
            continue;
        }
        if (write_index >= output_capacity) {
            return 0;
        }
        output[write_index] = byte;
        ++write_index;
        ++code;
        if (code == 0xff) {
            output[code_index] = code;
            code = 1;
            if (write_index >= output_capacity) {
                return 0;
            }
            code_index = write_index;
            ++write_index;
        }
    }

    output[code_index] = code;
    return write_index;
}

bool cobs_decode(const uint8_t* input, std::size_t input_length, uint8_t* output,
                 std::size_t output_capacity, std::size_t& output_length) {
    output_length = 0;
    if (input == nullptr || output == nullptr || input_length == 0) {
        return false;
    }

    std::size_t read_index = 0;
    std::size_t write_index = 0;

    while (read_index < input_length) {
        const uint8_t code = input[read_index];
        if (code == 0) {
            return false;  // a zero byte cannot appear inside a COBS block
        }
        ++read_index;
        const std::size_t run = static_cast<std::size_t>(code) - 1;
        if (read_index + run > input_length) {
            return false;  // the block overruns the record
        }
        if (write_index + run > output_capacity) {
            return false;  // never write past a fixed buffer, whatever the code byte claims
        }
        for (std::size_t offset = 0; offset < run; ++offset) {
            output[write_index + offset] = input[read_index + offset];
        }
        write_index += run;
        read_index += run;
        if (code != 0xff && read_index < input_length) {
            if (write_index >= output_capacity) {
                return false;
            }
            output[write_index] = 0;
            ++write_index;
        }
    }

    output_length = write_index;
    return true;
}

ValidationResult validate_record(const uint8_t* record, std::size_t length) {
    ValidationResult result;

    // 1. decoded length at least 18
    if (record == nullptr || length < MIN_DECODED_RECORD_SIZE) {
        result.error = RecordError::TOO_SHORT;
        return result;
    }

    RecordError error = RecordError::NONE;
    result.header_parsed = true;
    result.header = read_header(record);

    // 2. magic. An unknown magic is discarded silently; there is nothing to reply to.
    if (result.header.magic_0 != MAGIC_0 || result.header.magic_1 != MAGIC_1) {
        result.error = RecordError::BAD_MAGIC;
        return result;
    }

    // 3. supported major. Recorded but not returned yet: the specification requires a
    // version-mismatch reply to a *structurally valid* Hello request with a *valid CRC*,
    // and proving that needs checks 4 to 7. Reporting order is preserved because set_error
    // keeps only the first failure.
    const bool major_supported = (result.header.major == PROTOCOL_MAJOR);
    if (!major_supported) {
        set_error(error, RecordError::UNSUPPORTED_MAJOR);
    }

    // 4. flags / request-ID relationship
    const uint16_t flags = result.header.flags;
    const bool is_request = (flags & FLAG_REQUEST) != 0;
    const bool is_response = (flags & FLAG_RESPONSE) != 0;
    const bool is_event = (flags & FLAG_EVENT) != 0;
    const int role_count = (is_request ? 1 : 0) + (is_response ? 1 : 0) + (is_event ? 1 : 0);
    if (role_count != 1 || (flags & FLAG_RESERVED_MASK) != 0) {
        set_error(error, RecordError::BAD_FLAGS);
    } else if (is_event) {
        if (result.header.request_id != 0) {
            set_error(error, RecordError::BAD_FLAGS);
        }
    } else if (result.header.request_id == 0) {
        set_error(error, RecordError::BAD_FLAGS);
    }

    // 5. declared payload length. Computed by subtraction, never by addition, so a declared
    // length near 2^32 cannot overflow the comparison.
    const std::size_t actual_payload_length = length - MIN_DECODED_RECORD_SIZE;
    if (result.header.payload_length != actual_payload_length) {
        set_error(error, RecordError::LENGTH_MISMATCH);
    }

    // 6. maximum length
    if (result.header.payload_length > MAX_PAYLOAD_SIZE) {
        set_error(error, RecordError::TOO_LONG);
    }

    // 7. CRC over UsbHeader || payload
    const uint16_t expected = crc16_ccitt_false(record, length - CRC_SIZE);
    const uint16_t carried = read_u16_le(record + length - CRC_SIZE);
    result.crc_valid = (expected == carried);
    if (!result.crc_valid) {
        set_error(error, RecordError::BAD_CRC);
    }

    result.error = error;
    result.payload = record + HEADER_SIZE;
    result.payload_length = actual_payload_length;

    result.version_reply_allowed =
        (error == RecordError::UNSUPPORTED_MAJOR) && result.crc_valid && is_request &&
        result.header.message_type == static_cast<uint16_t>(MessageType::HELLO) &&
        result.header.payload_length == actual_payload_length &&
        result.header.payload_length <= MAX_PAYLOAD_SIZE;

    return result;
}

std::size_t encode_record(const UsbHeader& header, const uint8_t* payload,
                          std::size_t payload_length, uint8_t* output,
                          std::size_t output_capacity) {
    if (output == nullptr || payload_length > MAX_PAYLOAD_SIZE) {
        return 0;
    }
    if (payload == nullptr && payload_length != 0) {
        return 0;
    }
    if (header.payload_length != payload_length) {
        return 0;
    }

    uint8_t record[MAX_DECODED_RECORD_SIZE] = {};
    write_header(header, record);
    for (std::size_t index = 0; index < payload_length; ++index) {
        record[HEADER_SIZE + index] = payload[index];
    }
    const std::size_t body_length = HEADER_SIZE + payload_length;
    const uint16_t crc = crc16_ccitt_false(record, body_length);
    record[body_length] = static_cast<uint8_t>(crc & 0xff);
    record[body_length + 1] = static_cast<uint8_t>((crc >> 8) & 0xff);
    const std::size_t record_length = body_length + CRC_SIZE;

    const std::size_t encoded = cobs_encode(record, record_length, output, output_capacity);
    if (encoded == 0 || encoded >= output_capacity) {
        return 0;
    }
    output[encoded] = DELIMITER;
    return encoded + 1;
}

ReceiveOutcome RecordReceiver::push(uint8_t byte) {
    ReceiveOutcome outcome;

    if (byte != DELIMITER) {
        if (encoded_length_ < MAX_COBS_RECORD_SIZE) {
            encoded_[encoded_length_] = byte;
            ++encoded_length_;
            if (encoded_length_ > high_water_) {
                high_water_ = encoded_length_;
            }
        } else {
            // Past the encoded limit without a delimiter: stop storing and discard through
            // the next delimiter. No buffer grows and no length is trusted.
            overflowed_ = true;
        }
        return outcome;
    }

    const bool was_overflowed = overflowed_;
    const std::size_t encoded_length = encoded_length_;
    encoded_length_ = 0;
    overflowed_ = false;
    decoded_length_ = 0;

    outcome.status = ReceiveStatus::DISCARDED;

    if (was_overflowed) {
        outcome.reason = DiscardReason::OVERSIZE;
        return outcome;
    }
    if (encoded_length == 0) {
        outcome.reason = DiscardReason::EMPTY_DELIMITER;
        return outcome;
    }

    std::size_t decoded_length = 0;
    if (!cobs_decode(encoded_, encoded_length, decoded_, MAX_DECODED_RECORD_SIZE,
                     decoded_length)) {
        outcome.reason = DiscardReason::MALFORMED_COBS;
        return outcome;
    }

    decoded_length_ = decoded_length;
    outcome.validation = validate_record(decoded_, decoded_length);
    if (!outcome.validation.ok()) {
        outcome.reason = DiscardReason::INVALID_RECORD;
        return outcome;
    }

    outcome.status = ReceiveStatus::RECORD;
    outcome.reason = DiscardReason::NONE;
    return outcome;
}

void RecordReceiver::reset() {
    encoded_length_ = 0;
    decoded_length_ = 0;
    overflowed_ = false;
}

}  // namespace usb_protocol
}  // namespace obduck
