#pragma once

// Shared helpers for the usb_protocol host tests.
//
// Test-support only. It uses std::vector and std::string, which the protocol code itself
// must not, and it is never compiled into a component library.

#include "obduck/usb_protocol/framing.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace obduck {
namespace usb_protocol {
namespace test_support {

inline std::vector<uint8_t> hex_bytes(const vectors::JsonValue& value) {
    return vectors::require_bytes_from_hex(value.as_string());
}

inline std::string hex_text(const std::vector<uint8_t>& bytes) {
    return vectors::hex_from_bytes(bytes);
}

struct FeedResult {
    std::vector<std::vector<uint8_t>> records;
    std::vector<ReceiveOutcome> outcomes;   // every non-NEED_MORE outcome, in order
};

// Feeds a byte stream one byte at a time, which is how a serial reader sees it and is the
// only way a resynchronisation bug shows up.
inline FeedResult feed_stream(RecordReceiver& receiver, const std::vector<uint8_t>& stream) {
    FeedResult result;
    for (const uint8_t byte : stream) {
        const ReceiveOutcome outcome = receiver.push(byte);
        if (outcome.status == ReceiveStatus::NEED_MORE) {
            continue;
        }
        result.outcomes.push_back(outcome);
        if (outcome.status == ReceiveStatus::RECORD) {
            result.records.emplace_back(receiver.decoded(),
                                        receiver.decoded() + receiver.decoded_length());
        }
    }
    return result;
}

inline const char* error_name(RecordError error) {
    switch (error) {
        case RecordError::NONE:
            return "none";
        case RecordError::TOO_SHORT:
            return "too_short";
        case RecordError::BAD_MAGIC:
            return "bad_magic";
        case RecordError::UNSUPPORTED_MAJOR:
            return "unsupported_major";
        case RecordError::BAD_FLAGS:
            return "bad_flags";
        case RecordError::LENGTH_MISMATCH:
            return "length_mismatch";
        case RecordError::TOO_LONG:
            return "too_long";
        case RecordError::BAD_CRC:
            return "bad_crc";
    }
    return "unknown";
}

inline const char* reason_name(DiscardReason reason) {
    switch (reason) {
        case DiscardReason::NONE:
            return "none";
        case DiscardReason::EMPTY_DELIMITER:
            return "empty_delimiter";
        case DiscardReason::MALFORMED_COBS:
            return "malformed_cobs";
        case DiscardReason::OVERSIZE:
            return "oversize";
        case DiscardReason::INVALID_RECORD:
            return "invalid_record";
    }
    return "unknown";
}

}  // namespace test_support
}  // namespace usb_protocol
}  // namespace obduck
