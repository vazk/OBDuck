#pragma once

// The V1 provisioning bootstrap frame: its 16-byte header, fragmentation onto ESP-NOW frames,
// and reassembly (D-096).
//
// Normative: docs/14-wire-format.md § "V1 provisioning bootstrap - frozen", subsections
// "Frame" and "Session rules" (Reassembly). Vector class 12,
// schema/testvectors/provisioning_bootstrap_v1.json, pins every byte.
//
//   off  size  field
//     0  u8    magic       0xA8, never NetHeader's 0xA7
//     1  u8    major       1
//     2  u8    minor       0 sent; a higher one is accepted
//     3  u8    kind
//     4  8 B   session_id  C's random window identity
//    12  u16   seq         little-endian
//    14  u8    frag_index
//    15  u8    frag_total  1 .. 10
//    16  <=234 fragment    every fragment but the last carries exactly 234 bytes
//
// A message is at most 10 x 234 = 2340 bytes and fragment k starts at byte 234 k of it. The
// header's bytes 0-13 are the sealed record's AAD, which every fragment of a message shares.
//
// Both ends use this file: device C here, and the Console in TypeScript against the same
// vectors. B forwards frames unchanged and never reassembles; it may read bytes 0-13 to route.
// Nothing here allocates.

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bootstrap {

constexpr uint8_t MAGIC = 0xA8;
constexpr uint8_t MAJOR = 1;
constexpr uint8_t MINOR = 0;

constexpr std::size_t HEADER_BYTES = 16;
constexpr std::size_t AAD_BYTES = 14;  // magic .. seq
constexpr std::size_t FRAGMENT_BYTES = 234;
constexpr std::size_t MAX_FRAGMENTS = 10;
constexpr std::size_t MAX_MESSAGE_BYTES = MAX_FRAGMENTS * FRAGMENT_BYTES;  // 2340
constexpr std::size_t MAX_FRAME_BYTES = HEADER_BYTES + FRAGMENT_BYTES;      // 250
constexpr std::size_t SESSION_ID_BYTES = 8;

using SessionId = std::array<uint8_t, SESSION_ID_BYTES>;

enum class Kind : uint8_t {
    DISCOVERY = 0x01,
    PAKE_START = 0x10,
    PAKE_CHALLENGE = 0x11,
    PAKE_PROOF = 0x12,
    PAKE_CONFIRM = 0x13,
    PAKE_REJECT = 0x14,
    SEALED = 0x20
};

struct FrameHeader {
    uint8_t magic = 0;
    uint8_t major = 0;
    uint8_t minor = 0;
    uint8_t kind = 0;
    SessionId session_id = {};
    uint16_t seq = 0;
    uint8_t frag_index = 0;
    uint8_t frag_total = 0;
};

// Why a frame is not a well-formed bootstrap fragment. Every one is dropped. The major and the
// session_id are C's to judge (BootstrapDevice), not this file's.
enum class FrameError : uint8_t {
    NONE = 0,
    NOT_BOOTSTRAP = 1,        // magic is not 0xA8: drop silently
    TOO_SHORT = 2,            // under 16 bytes
    TOO_LONG = 3,             // over 250 bytes
    BAD_FRAG_TOTAL = 4,       // 0 or above 10
    BAD_FRAG_INDEX = 5,       // frag_index >= frag_total
    EMPTY_FRAGMENT = 6,       // no fragment bytes
    SHORT_FRAGMENT = 7        // a fragment before the last of other than 234 bytes
};

const char* frame_error_name(FrameError error);

// The visual identifier C shows beside the code and the Console beside the candidate: the
// first two bytes of session_id as four uppercase hexadecimal digits.
void visual_identifier(const SessionId& session_id, char out[4]);

// Reads and checks one frame's header and fragment length. `header_out` is filled whenever
// the frame is at least HEADER_BYTES long, so a caller can still route by it.
FrameError parse_frame(const uint8_t* frame, std::size_t length, FrameHeader& header_out);

// Writes this build's header: magic, MAJOR, MINOR, then the fields given.
void write_header(uint8_t out[HEADER_BYTES], Kind kind, const SessionId& session_id, uint16_t seq,
                  uint8_t frag_index, uint8_t frag_total);

// The number of fragments a message of `message_length` bytes takes, or 0 when it is empty
// or longer than MAX_MESSAGE_BYTES: a sender refuses those.
std::size_t fragment_count(std::size_t message_length);

// Writes fragment `frag_index` of `message` as one frame. Returns its length, or 0 when the
// message is refused, the index is out of range or `capacity` is too small.
std::size_t write_fragment(uint8_t* out, std::size_t capacity, Kind kind, const SessionId& session_id,
                           uint16_t seq, const uint8_t* message, std::size_t message_length,
                           std::size_t frag_index);

// One message at a time, as docs/14 § Reassembly says: a fragment whose seq, kind or
// frag_total differs from the message in progress replaces it, a repeated fragment overwrites
// its copy, and fragments may arrive in any order. A completed message stays readable until
// the next accept(), which starts a new one.
class Reassembler {
public:
    enum class Result : uint8_t {
        INCOMPLETE = 0,
        COMPLETE = 1,
        MALFORMED = 2  // dropped; the message in progress is untouched
    };

    Result accept(const uint8_t* frame, std::size_t length);

    void reset();

    // Valid after COMPLETE.
    const uint8_t* message() const {
        return message_;
    }

    std::size_t message_length() const {
        return message_length_;
    }

    uint8_t kind() const {
        return kind_;
    }

    uint16_t seq() const {
        return seq_;
    }

    // Bytes 0-13 of the fragment that started the message: the sealed record's AAD.
    const uint8_t* aad() const {
        return aad_;
    }

    FrameError last_error() const {
        return last_error_;
    }

private:
    bool in_progress_ = false;
    uint8_t kind_ = 0;
    uint16_t seq_ = 0;
    uint8_t frag_total_ = 0;
    uint16_t received_mask_ = 0;
    std::size_t last_fragment_length_ = 0;
    std::size_t message_length_ = 0;
    FrameError last_error_ = FrameError::NONE;
    uint8_t aad_[AAD_BYTES] = {};
    uint8_t message_[MAX_MESSAGE_BYTES] = {};
};

}  // namespace bootstrap
}  // namespace obduck
