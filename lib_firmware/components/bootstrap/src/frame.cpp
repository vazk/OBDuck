#include "obduck/bootstrap/frame.hpp"

#include <cstring>

namespace obduck {
namespace bootstrap {

const char* frame_error_name(FrameError error) {
    switch (error) {
        case FrameError::NONE:
            return "NONE";
        case FrameError::NOT_BOOTSTRAP:
            return "NOT_BOOTSTRAP";
        case FrameError::TOO_SHORT:
            return "TOO_SHORT";
        case FrameError::TOO_LONG:
            return "TOO_LONG";
        case FrameError::BAD_FRAG_TOTAL:
            return "BAD_FRAG_TOTAL";
        case FrameError::BAD_FRAG_INDEX:
            return "BAD_FRAG_INDEX";
        case FrameError::EMPTY_FRAGMENT:
            return "EMPTY_FRAGMENT";
        case FrameError::SHORT_FRAGMENT:
            return "SHORT_FRAGMENT";
    }
    return "?";
}

void visual_identifier(const SessionId& session_id, char out[4]) {
    static const char DIGITS[] = "0123456789ABCDEF";
    out[0] = DIGITS[session_id[0] >> 4];
    out[1] = DIGITS[session_id[0] & 0x0F];
    out[2] = DIGITS[session_id[1] >> 4];
    out[3] = DIGITS[session_id[1] & 0x0F];
}

FrameError parse_frame(const uint8_t* frame, std::size_t length, FrameHeader& header_out) {
    if (frame == nullptr || length < HEADER_BYTES) {
        return FrameError::TOO_SHORT;
    }
    header_out.magic = frame[0];
    header_out.major = frame[1];
    header_out.minor = frame[2];
    header_out.kind = frame[3];
    std::memcpy(header_out.session_id.data(), frame + 4, SESSION_ID_BYTES);
    header_out.seq = static_cast<uint16_t>(frame[12] | (frame[13] << 8));
    header_out.frag_index = frame[14];
    header_out.frag_total = frame[15];

    if (header_out.magic != MAGIC) {
        return FrameError::NOT_BOOTSTRAP;
    }
    if (length > MAX_FRAME_BYTES) {
        return FrameError::TOO_LONG;
    }
    if (header_out.frag_total == 0 || header_out.frag_total > MAX_FRAGMENTS) {
        return FrameError::BAD_FRAG_TOTAL;
    }
    if (header_out.frag_index >= header_out.frag_total) {
        return FrameError::BAD_FRAG_INDEX;
    }
    const std::size_t fragment_length = length - HEADER_BYTES;
    if (fragment_length == 0) {
        return FrameError::EMPTY_FRAGMENT;
    }
    const bool last = header_out.frag_index + 1 == header_out.frag_total;
    if (!last && fragment_length != FRAGMENT_BYTES) {
        return FrameError::SHORT_FRAGMENT;
    }
    return FrameError::NONE;
}

void write_header(uint8_t out[HEADER_BYTES], Kind kind, const SessionId& session_id, uint16_t seq,
                  uint8_t frag_index, uint8_t frag_total) {
    out[0] = MAGIC;
    out[1] = MAJOR;
    out[2] = MINOR;
    out[3] = static_cast<uint8_t>(kind);
    std::memcpy(out + 4, session_id.data(), SESSION_ID_BYTES);
    out[12] = static_cast<uint8_t>(seq & 0xFF);
    out[13] = static_cast<uint8_t>(seq >> 8);
    out[14] = frag_index;
    out[15] = frag_total;
}

std::size_t fragment_count(std::size_t message_length) {
    if (message_length == 0 || message_length > MAX_MESSAGE_BYTES) {
        return 0;
    }
    return (message_length + FRAGMENT_BYTES - 1) / FRAGMENT_BYTES;
}

std::size_t write_fragment(uint8_t* out, std::size_t capacity, Kind kind, const SessionId& session_id,
                           uint16_t seq, const uint8_t* message, std::size_t message_length,
                           std::size_t frag_index) {
    const std::size_t total = fragment_count(message_length);
    if (out == nullptr || message == nullptr || total == 0 || frag_index >= total) {
        return 0;
    }
    const std::size_t offset = FRAGMENT_BYTES * frag_index;
    const std::size_t remaining = message_length - offset;
    const std::size_t fragment_length = remaining < FRAGMENT_BYTES ? remaining : FRAGMENT_BYTES;
    if (capacity < HEADER_BYTES + fragment_length) {
        return 0;
    }
    write_header(out, kind, session_id, seq, static_cast<uint8_t>(frag_index),
                 static_cast<uint8_t>(total));
    std::memcpy(out + HEADER_BYTES, message + offset, fragment_length);
    return HEADER_BYTES + fragment_length;
}

Reassembler::Result Reassembler::accept(const uint8_t* frame, std::size_t length) {
    FrameHeader header;
    last_error_ = parse_frame(frame, length, header);
    if (last_error_ != FrameError::NONE) {
        return Result::MALFORMED;
    }

    if (!in_progress_ || header.seq != seq_ || header.kind != kind_ ||
        header.frag_total != frag_total_) {
        in_progress_ = true;
        seq_ = header.seq;
        kind_ = header.kind;
        frag_total_ = header.frag_total;
        received_mask_ = 0;
        last_fragment_length_ = 0;
        message_length_ = 0;
        std::memcpy(aad_, frame, AAD_BYTES);
    }

    const std::size_t fragment_length = length - HEADER_BYTES;
    std::memcpy(message_ + FRAGMENT_BYTES * header.frag_index, frame + HEADER_BYTES, fragment_length);
    received_mask_ = static_cast<uint16_t>(received_mask_ | (1u << header.frag_index));
    if (header.frag_index + 1 == frag_total_) {
        last_fragment_length_ = fragment_length;
    }

    const uint16_t all = static_cast<uint16_t>((1u << frag_total_) - 1u);
    if (received_mask_ != all) {
        return Result::INCOMPLETE;
    }
    message_length_ = FRAGMENT_BYTES * (frag_total_ - 1u) + last_fragment_length_;
    in_progress_ = false;
    return Result::COMPLETE;
}

void Reassembler::reset() {
    in_progress_ = false;
    kind_ = 0;
    seq_ = 0;
    frag_total_ = 0;
    received_mask_ = 0;
    last_fragment_length_ = 0;
    message_length_ = 0;
    last_error_ = FrameError::NONE;
    std::memset(aad_, 0, sizeof(aad_));
}

}  // namespace bootstrap
}  // namespace obduck
