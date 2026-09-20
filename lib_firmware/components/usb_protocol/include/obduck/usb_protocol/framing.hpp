#pragma once

// MVP Console USB product protocol — record framing.
//
// docs/17-mvp-usb-protocol.md § Record framing — frozen v1 is normative. This header
// implements it and nothing else: COBS, CRC-16/CCITT-FALSE, the 16-byte UsbHeader, and the
// ordered receive-side validation. Payload meaning lives in messages.hpp; who is allowed to
// ask for what lives in dispatcher.hpp.
//
// Two properties this code exists to guarantee, both of which are tested:
//
//   1. It never allocates. Every buffer is a fixed array sized from the frozen limits, so a
//      declared length cannot become an allocation size. usb_fuzz_test counts global
//      operator new calls across the whole parse path and requires zero.
//   2. It resynchronises. An empty delimiter, malformed COBS, an oversized record or a bad
//      CRC is discarded and the receiver resumes at the next delimiter with no residue.

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace usb_protocol {

// --- frozen constants ------------------------------------------------------

constexpr uint8_t MAGIC_0 = 0x4f;   // ASCII 'O'
constexpr uint8_t MAGIC_1 = 0x44;   // ASCII 'D'

constexpr uint8_t PROTOCOL_MAJOR = 1;
constexpr uint8_t PROTOCOL_MINOR = 0;

constexpr std::size_t HEADER_SIZE = 16;
constexpr std::size_t CRC_SIZE = 2;
constexpr std::size_t MIN_DECODED_RECORD_SIZE = HEADER_SIZE + CRC_SIZE;    // 18
constexpr std::size_t MAX_PAYLOAD_SIZE = 2048;
constexpr std::size_t MAX_DECODED_RECORD_SIZE = 2066;
constexpr std::size_t MAX_COBS_RECORD_SIZE = 2075;                         // without the delimiter
constexpr std::size_t MAX_WIRE_RECORD_SIZE = MAX_COBS_RECORD_SIZE + 1;     // 2076

constexpr uint8_t DELIMITER = 0x00;

// Flags. Exactly one of the first three is set; bits 3..15 are reserved and a record that
// sets one is rejected in protocol major 1.
constexpr uint16_t FLAG_REQUEST = 0x0001;
constexpr uint16_t FLAG_RESPONSE = 0x0002;
constexpr uint16_t FLAG_EVENT = 0x0004;
constexpr uint16_t FLAG_RESERVED_MASK = 0xfff8;

// --- header ----------------------------------------------------------------

struct UsbHeader {
    uint8_t magic_0 = MAGIC_0;
    uint8_t magic_1 = MAGIC_1;
    uint8_t major = PROTOCOL_MAJOR;
    uint8_t minor = PROTOCOL_MINOR;
    uint16_t message_type = 0;
    uint16_t flags = 0;
    uint32_t request_id = 0;
    uint32_t payload_length = 0;
};

// Little-endian, at the offsets in the specification table. `out` must hold HEADER_SIZE.
void write_header(const UsbHeader& header, uint8_t* out);

// Reads the 16 header bytes. The caller has already proved there are at least 18.
UsbHeader read_header(const uint8_t* record);

// --- CRC -------------------------------------------------------------------

// CRC-16/CCITT-FALSE: polynomial 0x1021, initial 0xffff, no reflection, final XOR 0x0000.
// It detects accidental corruption and supplies no authentication.
uint16_t crc16_ccitt_false(const uint8_t* data, std::size_t length);

// --- COBS ------------------------------------------------------------------

// Encodes `input` into `output`, which must hold cobs_encoded_size(input_length). Returns
// the number of bytes written, or 0 when the output is too small. The trailing delimiter is
// NOT written; encode_record() adds it.
std::size_t cobs_encode(const uint8_t* input, std::size_t input_length, uint8_t* output,
                        std::size_t output_capacity);

// Worst-case encoded size of `input_length` bytes: one overhead byte per 254-byte run.
constexpr std::size_t cobs_encoded_size(std::size_t input_length) {
    return input_length + (input_length / 254) + 1;
}

// Decodes one delimiter-free COBS block. Returns false for a zero code byte, a block that
// overruns the input, or output that would exceed `output_capacity` — malformed COBS is a
// discard, never a truncated success.
bool cobs_decode(const uint8_t* input, std::size_t input_length, uint8_t* output,
                 std::size_t output_capacity, std::size_t& output_length);

// --- receive-side validation ----------------------------------------------

// The ordered checks from docs/17-mvp-usb-protocol.md. The order is part of the
// specification: a record that fails two checks reports the earlier one.
enum class RecordError : uint8_t {
    NONE = 0,
    TOO_SHORT = 1,           // decoded length below 18
    BAD_MAGIC = 2,
    UNSUPPORTED_MAJOR = 3,
    BAD_FLAGS = 4,           // flags/request-ID relationship
    LENGTH_MISMATCH = 5,     // declared payload length is not the bytes present
    TOO_LONG = 6,            // declared payload length above the maximum
    BAD_CRC = 7
};

struct ValidationResult {
    RecordError error = RecordError::TOO_SHORT;
    bool header_parsed = false;
    bool crc_valid = false;
    // True only for a structurally valid Hello REQUEST with a valid CRC whose major is
    // unsupported. That single case gets a Hello response reporting UNSUPPORTED_MAJOR; every
    // other record under an unsupported major is discarded without processing its payload.
    bool version_reply_allowed = false;
    UsbHeader header;
    const uint8_t* payload = nullptr;
    std::size_t payload_length = 0;

    bool ok() const {
        return error == RecordError::NONE;
    }
};

// Validates a decoded record in the specified order. Performs no allocation and reads
// nothing outside [record, record + length).
ValidationResult validate_record(const uint8_t* record, std::size_t length);

// --- transmit --------------------------------------------------------------

// Builds one complete wire record: COBS(UsbHeader || payload || CRC) || 0x00. Returns the
// number of bytes written, or 0 when the payload is oversized or `output_capacity` is too
// small. It does not invent `payload_length`: the caller's header field must already equal
// `payload_length`, and a mismatch is refused rather than corrected, because a transmitter
// that quietly fixes its caller hides the bug on the receiving end.
std::size_t encode_record(const UsbHeader& header, const uint8_t* payload,
                          std::size_t payload_length, uint8_t* output,
                          std::size_t output_capacity);

// --- streaming receiver ----------------------------------------------------

enum class ReceiveStatus : uint8_t {
    NEED_MORE = 0,
    RECORD = 1,
    DISCARDED = 2
};

enum class DiscardReason : uint8_t {
    NONE = 0,
    EMPTY_DELIMITER = 1,
    MALFORMED_COBS = 2,
    OVERSIZE = 3,
    INVALID_RECORD = 4
};

struct ReceiveOutcome {
    ReceiveStatus status = ReceiveStatus::NEED_MORE;
    DiscardReason reason = DiscardReason::NONE;
    ValidationResult validation;
};

// Accumulates bytes until a delimiter, decodes, and validates. Fixed buffers only: after
// reaching the encoded limit without a delimiter it stops storing and discards through the
// next delimiter, so a stream that never delimits costs no memory and no time beyond the
// bytes themselves.
class RecordReceiver {
public:
    // Feeds one byte. When the result is RECORD, decoded()/decoded_length() hold the
    // validated record and outcome.validation points into it; both stay valid until the next
    // push(). When the result is DISCARDED the reason says why — and for the one case the
    // specification singles out, outcome.validation.version_reply_allowed is true.
    ReceiveOutcome push(uint8_t byte);

    void reset();

    const uint8_t* decoded() const {
        return decoded_;
    }

    std::size_t decoded_length() const {
        return decoded_length_;
    }

    std::size_t encoded_used() const {
        return encoded_length_;
    }

    // High-water mark since construction or reset_high_water(). The fuzzer asserts this
    // never exceeds MAX_COBS_RECORD_SIZE no matter what it feeds.
    std::size_t high_water() const {
        return high_water_;
    }

    void reset_high_water() {
        high_water_ = 0;
    }

private:
    uint8_t encoded_[MAX_COBS_RECORD_SIZE] = {};
    uint8_t decoded_[MAX_DECODED_RECORD_SIZE] = {};
    std::size_t encoded_length_ = 0;
    std::size_t decoded_length_ = 0;
    std::size_t high_water_ = 0;
    bool overflowed_ = false;
};

}  // namespace usb_protocol
}  // namespace obduck
