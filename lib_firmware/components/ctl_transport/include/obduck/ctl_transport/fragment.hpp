#pragma once

// The ctl fragment: the 11-byte header, the flags, and the ACK, NACK and close records.
//
// Normative: docs/14-wire-format.md section "CTL plane" (D-074, D-077 to D-079). Every offset
// is frozen.
//
//   Off  Size  Field
//   0    u16   stream_id    nonzero
//   2    u32   frag_index
//   6    u32   frag_total
//   10   u8    flags        OPEN 0x01, DATA 0x02, ACK 0x04, NACK 0x08, CLOSE 0x10, CRITICAL 0x20
//   11   -     payload      message bytes, or a record
//
// Little-endian throughout. This is the plaintext radio_session hands up from
// Receiver::on_ctl() and takes in send_ctl_frame(); it is already authenticated, so nothing
// here checks integrity. What it checks is shape: parse_fragment() refuses every frame
// docs/14 calls MALFORMED that can be judged from the frame alone. The rules that need a
// stream's state - a frag_total that changes between fragments, a CRITICAL flag that
// disagrees with the envelope - belong to the stream and the dispatcher.
//
// Vector class 13, schema/testvectors/radio_ctl_fragment_v1.json, is the test: every valid
// frame parses to its stated fields and every refusal is refused.

#include "obduck/wire/frame.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace ctl_transport {

constexpr std::size_t FRAGMENT_HEADER_BYTES = 11;

// The largest ctl plaintext: a 250-byte frame less the NetHeader and the tag.
constexpr std::size_t MAX_FRAGMENT_BYTES = wire::MAX_PLAINTEXT_BYTES;

// Message data in every fragment but a message's last (D-077 rule 2).
constexpr std::size_t FRAGMENT_PAYLOAD_BYTES = MAX_FRAGMENT_BYTES - FRAGMENT_HEADER_BYTES;

constexpr std::size_t CLOSE_RECORD_BYTES = 4;
constexpr std::size_t ACK_RECORD_BYTES = 8;
constexpr std::size_t MAX_NACK_ENTRIES = 16;

// The data a DATA|CLOSE fragment can carry after its close record.
constexpr std::size_t CLOSING_PAYLOAD_BYTES = FRAGMENT_PAYLOAD_BYTES - CLOSE_RECORD_BYTES;

static_assert(FRAGMENT_PAYLOAD_BYTES == 211, "docs/14: 211 bytes of fragment payload");
static_assert(CLOSING_PAYLOAD_BYTES == 207, "docs/14: 207 bytes after a close record");

constexpr uint8_t FLAG_OPEN = 0x01;
constexpr uint8_t FLAG_DATA = 0x02;
constexpr uint8_t FLAG_ACK = 0x04;
constexpr uint8_t FLAG_NACK = 0x08;
constexpr uint8_t FLAG_CLOSE = 0x10;
constexpr uint8_t FLAG_CRITICAL = 0x20;

// Bits 6 and 7: zero on transmit, ignored on receive (D-053).
constexpr uint8_t FLAG_RESERVED_MASK = 0xC0;

// The close-code registry. Values are permanent and appended only; a code this build does
// not know still decodes, because a later minor may append one, and it is a failure.
enum class CloseCode : uint16_t {
    COMPLETE = 0,
    TIMEOUT = 1,
    RETRY_EXHAUSTED = 2,
    CANCELLED = 3,
    MALFORMED = 4,
    UNSUPPORTED = 5,
    UNSUPPORTED_CRITICAL = 6,
    TOO_LARGE = 7,
    INTEGRITY_FAILED = 8,
    BUSY = 9,
    PEER_RESTARTED = 10,
    INTERNAL_ERROR = 11,
    UNKNOWN_STREAM = 12,
    RATE_LIMITED = 13
};

constexpr uint16_t CLOSE_CODE_COUNT = 14;

// Stable name for a registered code; nullptr for one this build does not know.
const char* close_code_name(uint16_t code);

// What a valid frame is, by its flags with the reserved bits removed.
enum class FrameKind : uint8_t {
    // OPEN|DATA, with or without CRITICAL: the initiator's first frame, fragment 0.
    OPEN_DATA = 0,
    DATA = 1,
    // The last fragment of a stream's final message, after a close record.
    DATA_CLOSE = 2,
    ACK = 3,
    NACK = 4,
    // A bare CLOSE: a close record and nothing else.
    CLOSE = 5
};

const char* frame_kind_name(FrameKind kind);

// Why parse_fragment() refused a frame. Every one of them is MALFORMED on the wire; the
// reason is for counters and test output, and logic never branches on it.
enum class ParseError : uint8_t {
    NONE = 0,
    // Shorter than the header, or longer than any ctl plaintext.
    LENGTH = 1,
    STREAM_ID_ZERO = 2,
    // Not one of the seven valid combinations.
    FLAGS = 3,
    // On a DATA frame: frag_total 0, or frag_index >= frag_total.
    INDEX = 4,
    // OPEN on a fragment other than 0.
    OPEN_NOT_FIRST = 5,
    // CLOSE on a DATA frame that is not the message's last fragment.
    CLOSE_NOT_LAST = 6,
    // A fragment before the last that does not carry exactly 211 bytes.
    SHORT_FRAGMENT = 7,
    // ACK, NACK or bare CLOSE with a nonzero frag_index or frag_total.
    RECORD_FRAGMENT_FIELDS = 8,
    ACK_RECORD = 9,
    // Empty, more than 16 entries, or shorter than its count.
    NACK_RECORD = 10,
    CLOSE_RECORD = 11,
    // A DATA|CLOSE whose code is not COMPLETE: a failure is a bare CLOSE (D-079).
    CLOSE_CODE = 12
};

const char* parse_error_name(ParseError error);

struct AckRecord {
    // Every fragment below this has arrived.
    uint32_t contiguous = 0;
    // Bit k: fragment contiguous + 1 + k has arrived too.
    uint32_t selective = 0;
};

struct NackRecord {
    uint8_t count = 0;
    uint32_t indices[MAX_NACK_ENTRIES] = {};
};

struct CloseRecord {
    uint16_t code = 0;
    // Code-specific and diagnostic. Logic never branches on it.
    uint16_t detail = 0;
};

// A parsed fragment. `data` points into the bytes handed to parse_fragment() and is valid
// only as long as they are.
struct Fragment {
    uint16_t stream_id = 0;
    uint32_t frag_index = 0;
    uint32_t frag_total = 0;
    // As received, reserved bits included.
    uint8_t flags = 0;
    FrameKind kind = FrameKind::DATA;
    bool critical = false;

    // OPEN_DATA, DATA, DATA_CLOSE: this fragment's message bytes.
    const uint8_t* data = nullptr;
    std::size_t data_length = 0;

    // DATA_CLOSE and CLOSE.
    CloseRecord close;
    AckRecord ack;
    NackRecord nack;
};

// Parses one ctl plaintext. On success fills `fragment_out` and returns true. On failure
// returns false and, when `error_out` is given, says why.
bool parse_fragment(const uint8_t* bytes, std::size_t length, Fragment& fragment_out,
                    ParseError* error_out = nullptr);

// The encoders write one fragment into `out` and return its length, or 0 when the arguments
// describe a frame parse_fragment() would refuse or it does not fit `capacity`. They never
// set a reserved bit.

// OPEN|DATA (fragment 0, with CRITICAL when `critical`) or DATA.
std::size_t encode_data(uint8_t* out, std::size_t capacity, uint16_t stream_id,
                        uint32_t frag_index, uint32_t frag_total, bool open, bool critical,
                        const uint8_t* data, std::size_t data_length);

// DATA|CLOSE: the last fragment of a stream's final message. Its code is COMPLETE (D-079);
// `close` supplies the detail.
std::size_t encode_data_close(uint8_t* out, std::size_t capacity, uint16_t stream_id,
                              uint32_t frag_index, uint32_t frag_total, const CloseRecord& close,
                              const uint8_t* data, std::size_t data_length);

std::size_t encode_ack(uint8_t* out, std::size_t capacity, uint16_t stream_id,
                       const AckRecord& ack);

std::size_t encode_nack(uint8_t* out, std::size_t capacity, uint16_t stream_id,
                        const uint32_t* indices, uint8_t count);

std::size_t encode_close(uint8_t* out, std::size_t capacity, uint16_t stream_id,
                         const CloseRecord& close);

}  // namespace ctl_transport
}  // namespace obduck
