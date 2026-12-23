#include "obduck/ctl_transport/fragment.hpp"

#include <cstring>

namespace obduck {
namespace ctl_transport {
namespace {

constexpr std::size_t OFFSET_STREAM_ID = 0;
constexpr std::size_t OFFSET_FRAG_INDEX = 2;
constexpr std::size_t OFFSET_FRAG_TOTAL = 6;
constexpr std::size_t OFFSET_FLAGS = 10;

uint16_t read_u16(const uint8_t* bytes) {
    return static_cast<uint16_t>(bytes[0] | (bytes[1] << 8));
}

uint32_t read_u32(const uint8_t* bytes) {
    return static_cast<uint32_t>(bytes[0]) | (static_cast<uint32_t>(bytes[1]) << 8) |
           (static_cast<uint32_t>(bytes[2]) << 16) | (static_cast<uint32_t>(bytes[3]) << 24);
}

void write_u16(uint8_t* bytes, uint16_t value) {
    bytes[0] = static_cast<uint8_t>(value);
    bytes[1] = static_cast<uint8_t>(value >> 8);
}

void write_u32(uint8_t* bytes, uint32_t value) {
    bytes[0] = static_cast<uint8_t>(value);
    bytes[1] = static_cast<uint8_t>(value >> 8);
    bytes[2] = static_cast<uint8_t>(value >> 16);
    bytes[3] = static_cast<uint8_t>(value >> 24);
}

void write_header(uint8_t* out, uint16_t stream_id, uint32_t frag_index, uint32_t frag_total,
                  uint8_t flags) {
    write_u16(out + OFFSET_STREAM_ID, stream_id);
    write_u32(out + OFFSET_FRAG_INDEX, frag_index);
    write_u32(out + OFFSET_FRAG_TOTAL, frag_total);
    out[OFFSET_FLAGS] = flags;
}

// The seven valid combinations, reserved bits already removed.
bool kind_of(uint8_t flags, FrameKind& kind_out) {
    switch (flags) {
        case FLAG_OPEN | FLAG_DATA:
        case FLAG_OPEN | FLAG_DATA | FLAG_CRITICAL:
            kind_out = FrameKind::OPEN_DATA;
            return true;
        case FLAG_DATA:
            kind_out = FrameKind::DATA;
            return true;
        case FLAG_DATA | FLAG_CLOSE:
            kind_out = FrameKind::DATA_CLOSE;
            return true;
        case FLAG_ACK:
            kind_out = FrameKind::ACK;
            return true;
        case FLAG_NACK:
            kind_out = FrameKind::NACK;
            return true;
        case FLAG_CLOSE:
            kind_out = FrameKind::CLOSE;
            return true;
        default:
            return false;
    }
}

bool refuse(ParseError error, ParseError* error_out) {
    if (error_out != nullptr) {
        *error_out = error;
    }
    return false;
}

// What every DATA-carrying fragment must satisfy, from the header alone (docs/14 § Flags).
// `payload_length` is everything after the header; `data_length` is the message bytes in it.
ParseError check_data_fragment(FrameKind kind, uint32_t frag_index, uint32_t frag_total,
                               std::size_t data_length) {
    if (frag_total == 0 || frag_index >= frag_total) {
        return ParseError::INDEX;
    }
    if (kind == FrameKind::OPEN_DATA && frag_index != 0) {
        return ParseError::OPEN_NOT_FIRST;
    }
    const bool last = frag_index == frag_total - 1;
    if (kind == FrameKind::DATA_CLOSE && !last) {
        return ParseError::CLOSE_NOT_LAST;
    }
    // D-077 rule 2. A DATA|CLOSE is always the last, so this never asks it for 211 bytes.
    // D-078's one exception: at frag_total - 2, 208 to 210 bytes, which are more than fit after
    // a close record. That an empty DATA|CLOSE follows is the stream's check; a frame cannot
    // see its successor.
    if (!last && data_length != FRAGMENT_PAYLOAD_BYTES) {
        const bool before_last = frag_index == frag_total - 2;
        if (!before_last || data_length <= CLOSING_PAYLOAD_BYTES) {
            return ParseError::SHORT_FRAGMENT;
        }
    }
    return ParseError::NONE;
}

}  // namespace

const char* close_code_name(uint16_t code) {
    switch (static_cast<CloseCode>(code)) {
        case CloseCode::COMPLETE:
            return "COMPLETE";
        case CloseCode::TIMEOUT:
            return "TIMEOUT";
        case CloseCode::RETRY_EXHAUSTED:
            return "RETRY_EXHAUSTED";
        case CloseCode::CANCELLED:
            return "CANCELLED";
        case CloseCode::MALFORMED:
            return "MALFORMED";
        case CloseCode::UNSUPPORTED:
            return "UNSUPPORTED";
        case CloseCode::UNSUPPORTED_CRITICAL:
            return "UNSUPPORTED_CRITICAL";
        case CloseCode::TOO_LARGE:
            return "TOO_LARGE";
        case CloseCode::INTEGRITY_FAILED:
            return "INTEGRITY_FAILED";
        case CloseCode::BUSY:
            return "BUSY";
        case CloseCode::PEER_RESTARTED:
            return "PEER_RESTARTED";
        case CloseCode::INTERNAL_ERROR:
            return "INTERNAL_ERROR";
        case CloseCode::UNKNOWN_STREAM:
            return "UNKNOWN_STREAM";
        case CloseCode::RATE_LIMITED:
            return "RATE_LIMITED";
    }
    return nullptr;
}

const char* frame_kind_name(FrameKind kind) {
    switch (kind) {
        case FrameKind::OPEN_DATA:
            return "OPEN_DATA";
        case FrameKind::DATA:
            return "DATA";
        case FrameKind::DATA_CLOSE:
            return "DATA_CLOSE";
        case FrameKind::ACK:
            return "ACK";
        case FrameKind::NACK:
            return "NACK";
        case FrameKind::CLOSE:
            return "CLOSE";
    }
    return "UNKNOWN";
}

const char* parse_error_name(ParseError error) {
    switch (error) {
        case ParseError::NONE:
            return "NONE";
        case ParseError::LENGTH:
            return "LENGTH";
        case ParseError::STREAM_ID_ZERO:
            return "STREAM_ID_ZERO";
        case ParseError::FLAGS:
            return "FLAGS";
        case ParseError::INDEX:
            return "INDEX";
        case ParseError::OPEN_NOT_FIRST:
            return "OPEN_NOT_FIRST";
        case ParseError::CLOSE_NOT_LAST:
            return "CLOSE_NOT_LAST";
        case ParseError::SHORT_FRAGMENT:
            return "SHORT_FRAGMENT";
        case ParseError::RECORD_FRAGMENT_FIELDS:
            return "RECORD_FRAGMENT_FIELDS";
        case ParseError::ACK_RECORD:
            return "ACK_RECORD";
        case ParseError::NACK_RECORD:
            return "NACK_RECORD";
        case ParseError::CLOSE_RECORD:
            return "CLOSE_RECORD";
        case ParseError::CLOSE_CODE:
            return "CLOSE_CODE";
    }
    return "UNKNOWN";
}

bool parse_fragment(const uint8_t* bytes, std::size_t length, Fragment& fragment_out,
                    ParseError* error_out) {
    if (bytes == nullptr || length < FRAGMENT_HEADER_BYTES || length > MAX_FRAGMENT_BYTES) {
        return refuse(ParseError::LENGTH, error_out);
    }

    Fragment fragment;
    fragment.stream_id = read_u16(bytes + OFFSET_STREAM_ID);
    fragment.frag_index = read_u32(bytes + OFFSET_FRAG_INDEX);
    fragment.frag_total = read_u32(bytes + OFFSET_FRAG_TOTAL);
    fragment.flags = bytes[OFFSET_FLAGS];

    if (fragment.stream_id == 0) {
        return refuse(ParseError::STREAM_ID_ZERO, error_out);
    }
    const uint8_t flags = static_cast<uint8_t>(fragment.flags & ~FLAG_RESERVED_MASK);
    if (!kind_of(flags, fragment.kind)) {
        return refuse(ParseError::FLAGS, error_out);
    }
    fragment.critical = (flags & FLAG_CRITICAL) != 0;

    const uint8_t* payload = bytes + FRAGMENT_HEADER_BYTES;
    const std::size_t payload_length = length - FRAGMENT_HEADER_BYTES;

    if ((flags & FLAG_DATA) != 0) {
        const uint8_t* data = payload;
        std::size_t data_length = payload_length;
        if (fragment.kind == FrameKind::DATA_CLOSE) {
            if (payload_length < CLOSE_RECORD_BYTES) {
                return refuse(ParseError::CLOSE_RECORD, error_out);
            }
            fragment.close.code = read_u16(payload);
            fragment.close.detail = read_u16(payload + 2);
            if (fragment.close.code != static_cast<uint16_t>(CloseCode::COMPLETE)) {
                return refuse(ParseError::CLOSE_CODE, error_out);
            }
            data += CLOSE_RECORD_BYTES;
            data_length -= CLOSE_RECORD_BYTES;
        }
        const ParseError error = check_data_fragment(fragment.kind, fragment.frag_index,
                                                     fragment.frag_total, data_length);
        if (error != ParseError::NONE) {
            return refuse(error, error_out);
        }
        fragment.data = data;
        fragment.data_length = data_length;
        fragment_out = fragment;
        return true;
    }

    // ACK, NACK and a bare CLOSE carry 0/0 (D-077 rule 1). Bytes after a record are ignored:
    // a later minor may extend one (D-053).
    if (fragment.frag_index != 0 || fragment.frag_total != 0) {
        return refuse(ParseError::RECORD_FRAGMENT_FIELDS, error_out);
    }
    switch (fragment.kind) {
        case FrameKind::ACK:
            if (payload_length < ACK_RECORD_BYTES) {
                return refuse(ParseError::ACK_RECORD, error_out);
            }
            fragment.ack.contiguous = read_u32(payload);
            fragment.ack.selective = read_u32(payload + 4);
            break;
        case FrameKind::NACK: {
            if (payload_length < 1) {
                return refuse(ParseError::NACK_RECORD, error_out);
            }
            const uint8_t count = payload[0];
            if (count == 0 || count > MAX_NACK_ENTRIES || payload_length < 1 + 4u * count) {
                return refuse(ParseError::NACK_RECORD, error_out);
            }
            fragment.nack.count = count;
            for (uint8_t i = 0; i < count; ++i) {
                fragment.nack.indices[i] = read_u32(payload + 1 + 4u * i);
            }
            break;
        }
        case FrameKind::CLOSE:
            if (payload_length < CLOSE_RECORD_BYTES) {
                return refuse(ParseError::CLOSE_RECORD, error_out);
            }
            fragment.close.code = read_u16(payload);
            fragment.close.detail = read_u16(payload + 2);
            break;
        default:
            return refuse(ParseError::FLAGS, error_out);
    }
    fragment_out = fragment;
    return true;
}

std::size_t encode_data(uint8_t* out, std::size_t capacity, uint16_t stream_id,
                        uint32_t frag_index, uint32_t frag_total, bool open, bool critical,
                        const uint8_t* data, std::size_t data_length) {
    const FrameKind kind = open ? FrameKind::OPEN_DATA : FrameKind::DATA;
    const std::size_t length = FRAGMENT_HEADER_BYTES + data_length;
    if (out == nullptr || stream_id == 0 || (critical && !open) ||
        (data == nullptr && data_length != 0) || length > MAX_FRAGMENT_BYTES || length > capacity ||
        check_data_fragment(kind, frag_index, frag_total, data_length) != ParseError::NONE) {
        return 0;
    }
    uint8_t flags = FLAG_DATA;
    if (open) {
        flags |= FLAG_OPEN;
    }
    if (critical) {
        flags |= FLAG_CRITICAL;
    }
    write_header(out, stream_id, frag_index, frag_total, flags);
    if (data_length != 0) {
        std::memcpy(out + FRAGMENT_HEADER_BYTES, data, data_length);
    }
    return length;
}

std::size_t encode_data_close(uint8_t* out, std::size_t capacity, uint16_t stream_id,
                              uint32_t frag_index, uint32_t frag_total, const CloseRecord& close,
                              const uint8_t* data, std::size_t data_length) {
    const std::size_t length = FRAGMENT_HEADER_BYTES + CLOSE_RECORD_BYTES + data_length;
    if (out == nullptr || stream_id == 0 || (data == nullptr && data_length != 0) ||
        close.code != static_cast<uint16_t>(CloseCode::COMPLETE) || length > MAX_FRAGMENT_BYTES ||
        length > capacity ||
        check_data_fragment(FrameKind::DATA_CLOSE, frag_index, frag_total, data_length) !=
            ParseError::NONE) {
        return 0;
    }
    write_header(out, stream_id, frag_index, frag_total, FLAG_DATA | FLAG_CLOSE);
    write_u16(out + FRAGMENT_HEADER_BYTES, close.code);
    write_u16(out + FRAGMENT_HEADER_BYTES + 2, close.detail);
    if (data_length != 0) {
        std::memcpy(out + FRAGMENT_HEADER_BYTES + CLOSE_RECORD_BYTES, data, data_length);
    }
    return length;
}

std::size_t encode_ack(uint8_t* out, std::size_t capacity, uint16_t stream_id,
                       const AckRecord& ack) {
    const std::size_t length = FRAGMENT_HEADER_BYTES + ACK_RECORD_BYTES;
    if (out == nullptr || stream_id == 0 || length > capacity) {
        return 0;
    }
    write_header(out, stream_id, 0, 0, FLAG_ACK);
    write_u32(out + FRAGMENT_HEADER_BYTES, ack.contiguous);
    write_u32(out + FRAGMENT_HEADER_BYTES + 4, ack.selective);
    return length;
}

std::size_t encode_nack(uint8_t* out, std::size_t capacity, uint16_t stream_id,
                        const uint32_t* indices, uint8_t count) {
    const std::size_t length = FRAGMENT_HEADER_BYTES + 1 + 4u * count;
    if (out == nullptr || stream_id == 0 || indices == nullptr || count == 0 ||
        count > MAX_NACK_ENTRIES || length > capacity) {
        return 0;
    }
    write_header(out, stream_id, 0, 0, FLAG_NACK);
    out[FRAGMENT_HEADER_BYTES] = count;
    for (uint8_t i = 0; i < count; ++i) {
        write_u32(out + FRAGMENT_HEADER_BYTES + 1 + 4u * i, indices[i]);
    }
    return length;
}

std::size_t encode_close(uint8_t* out, std::size_t capacity, uint16_t stream_id,
                         const CloseRecord& close) {
    const std::size_t length = FRAGMENT_HEADER_BYTES + CLOSE_RECORD_BYTES;
    if (out == nullptr || stream_id == 0 || length > capacity) {
        return 0;
    }
    write_header(out, stream_id, 0, 0, FLAG_CLOSE);
    write_u16(out + FRAGMENT_HEADER_BYTES, close.code);
    write_u16(out + FRAGMENT_HEADER_BYTES + 2, close.detail);
    return length;
}

}  // namespace ctl_transport
}  // namespace obduck
