#pragma once

// The RT plane body - the frozen fixed layout (D-066).
//
// Normative: docs/14-wire-format.md section "RT plane - frozen fixed layout", and D-055
// for the 16-slot bound.
//
// Body header, 9 bytes:
//
//   Off  Size  Field
//   0    u8    dict_id    session-bound dictionary identifier
//   1    u8    topic_id
//   2    u48   t_us       monotonic microseconds since sender boot
//   8    u8    n_groups   number of acquisition groups that follow
//
// Then n_groups x acquisition group, 4 bytes of header each:
//
//   Off  Size  Field
//   0    u16   age_ms     age of this group's samples relative to t_us; 0xFFFF = stale
//   2    u16   present    bitmap of which of the topic's 16 slots are in this group
//   4    -     f32[popcount(present)]   values in ascending slot order
//
// D-055: a topic carries at most 16 slots, which is why `present` is a u16 and not the u32
// an earlier draft used. The number is a static-allocation bound, not an encoding limit -
// it is the compile-time array size that keeps this path free of malloc. Because the field
// is exactly 16 bits wide, every representable bit is a real slot: there are no reserved
// high bits to police, and no way to express a slot index the receiver cannot hold.
//
// Two sizes from that document are the arithmetic this file has to reproduce, and
// wire_rt_test.cpp asserts both against real encoded bytes rather than against a comment:
//
//   one group,  16 signals   12 + 9 + 4     + 64 + 16 = 105 bytes
//   three groups, 16 signals 12 + 9 + 3 * 4 + 64 + 16 = 113 bytes
//
// WHY THERE IS NO DECODED-FRAME STRUCT HERE. A body may declare up to 255 groups, and a
// struct able to hold every one of them would be several kilobytes of static state invented
// by this file rather than required by the specification. So the encoder takes the caller's
// own array of groups and the reader parses in place, handing back one group at a time into
// storage the caller owns. Nothing here allocates, and no group ceiling is invented.

#include "obduck/wire/frame.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace wire {

// D-055. Durable invariant, and it applies under either RT candidate.
constexpr std::size_t MAX_SLOTS_PER_TOPIC = 16;

// dict_id (1) + topic_id (1) + t_us (6) + n_groups (1).
constexpr std::size_t RT_BODY_HEADER_BYTES = 9;

// age_ms (2) + present (2). The f32 array starts at offset 4.
constexpr std::size_t RT_GROUP_HEADER_BYTES = 4;

// IEEE-754 binary32, little-endian.
constexpr std::size_t RT_VALUE_BYTES = 4;

// t_us is 48 bits - 8.9 years of uptime. The earlier u32 microsecond field wrapped after
// 71 minutes, which a track day exceeds routinely.
constexpr uint64_t RT_T_US_MAX = 0x0000FFFFFFFFFFFFull;

// n_groups is a u8.
constexpr std::size_t MAX_RT_GROUPS = 255;

// 0xFFFF in age_ms means stale/unknown. Invariant 2: stale is a failure state, not a value.
constexpr uint16_t RT_AGE_STALE_UNKNOWN = 0xFFFF;

// Every bit of a u16 present bitmap is a slot, so the all-slots mask is the whole field.
constexpr uint16_t RT_PRESENT_ALL_SLOTS = 0xFFFFu;

static_assert(sizeof(uint16_t) * 8 == MAX_SLOTS_PER_TOPIC,
              "present is a u16 and bit k is slot k, so the bitmap is exactly "
              "MAX_SLOTS_PER_TOPIC bits wide (D-055)");

// Number of values a group carries: popcount over the 16 bits of `present`.
//
// The loop is bounded by MAX_SLOTS_PER_TOPIC, not by the width of whatever type the bitmap
// is held in. A bound that tracked the holding type is exactly how a narrowing like D-055
// leaves a stale 32 behind.
std::size_t rt_present_count(uint16_t present);

// True when slot `index` is carried by this bitmap. Slots at or beyond MAX_SLOTS_PER_TOPIC
// do not exist and are always false.
bool rt_slot_present(uint16_t present, std::size_t slot);

// Encoded size of one group: header plus one f32 per present slot.
std::size_t rt_group_bytes(uint16_t present);

// Encoded size of a complete frame carrying `body_bytes` of RT body: the cleartext
// NetHeader, the body, and the Poly1305 tag.
constexpr std::size_t rt_frame_bytes(std::size_t body_bytes) {
    return NET_HEADER_BYTES + body_bytes + crypto::AEAD_TAG_BYTES;
}

// One acquisition group.
//
// `values` is indexed BY SLOT, not packed: values[k] is slot k, and only the slots whose
// bit is set in `present` are written to the wire, in ascending slot order. Indexing by
// slot is deliberate - a packed array makes "which value is this?" depend on the bitmap,
// and the failure mode of getting that wrong is a gauge showing the wrong signal rather
// than a decode error.
//
// NaN is the "no value" sentinel for a present slot whose acquisition failed, and it is
// carried through unchanged: this codec never inspects a value.
struct RtGroup {
    uint16_t age_ms = RT_AGE_STALE_UNKNOWN;
    uint16_t present = 0;
    float values[MAX_SLOTS_PER_TOPIC] = {};
};

struct RtBodyHeader {
    uint8_t dict_id = 0;
    uint8_t topic_id = 0;
    uint64_t t_us = 0;
    uint8_t group_count = 0;
};

enum class RtEncodeStatus : uint8_t {
    OK = 0,
    INVALID_ARGUMENT = 1,
    // More groups than n_groups can express.
    TOO_MANY_GROUPS = 2,
    // t_us does not fit in 48 bits.
    TIME_OUT_OF_RANGE = 3,
    // The caller's buffer is smaller than the encoding needs.
    OUTPUT_TOO_SMALL = 4,
    // The body is larger than any frame this system can carry, so it could never be
    // published. Refused where it is built rather than at transmit time.
    BODY_TOO_LARGE = 5
};

const char* rt_encode_status_name(RtEncodeStatus status);

enum class RtDecodeStatus : uint8_t {
    OK = 0,
    INVALID_ARGUMENT = 1,
    // Fewer than RT_BODY_HEADER_BYTES arrived.
    TOO_SHORT = 2,
    // A declared group's header or values run off the end of the body. Fail closed: a
    // short read here would hand a renderer values that were never sent.
    TRUNCATED_GROUP = 3
};

const char* rt_decode_status_name(RtDecodeStatus status);

// Total encoded size of a body with these groups, or 0 when `groups` is null and
// `group_count` is nonzero.
std::size_t rt_body_bytes(const RtGroup* groups, std::size_t group_count);

// Serializes the body into `out`.
//
// `groups` is the caller's array, so this function invents no group ceiling and holds no
// state. `body_length_out` is the number of bytes written.
RtEncodeStatus encode_rt_body(const RtBodyHeader& header, const RtGroup* groups,
                              std::size_t group_count, uint8_t* out, std::size_t capacity,
                              std::size_t& body_length_out);

// Reads an RT body in place.
//
// parse() validates the whole body before any accessor answers, so a truncated group is a
// decode failure rather than a group that reads as empty. The reader holds a pointer to the
// caller's buffer and copies nothing until group_at() is called; that buffer must outlive
// the reader.
class RtReader {
public:
    RtReader() = default;

    RtDecodeStatus parse(const uint8_t* body, std::size_t length);

    bool is_parsed() const {
        return parsed_;
    }

    const RtBodyHeader& header() const {
        return header_;
    }

    std::size_t group_count() const {
        return parsed_ ? header_.group_count : 0;
    }

    // Copies group `index` into `group_out`. Returns false when the reader has not parsed
    // or the index is beyond n_groups. Slots absent from `present` are left at 0.0f, which
    // a caller must not read: `present` is the only thing that says which values are real.
    bool group_at(std::size_t index, RtGroup& group_out) const;

    // Bytes the body header and the declared groups occupy.
    std::size_t consumed_bytes() const {
        return parsed_ ? consumed_ : 0;
    }

    // Bytes after the last declared group.
    //
    // D-053: a receiver that sees a higher minor accepts the frame and ignores what it does
    // not understand, and a backward-compatible addition within a major is exactly what
    // lands here. So trailing bytes are reported, not refused - refusing them would turn
    // every compatible addition into a flag day. They are still counted, so a caller that
    // wants to log or reject them can.
    std::size_t trailing_bytes() const {
        return parsed_ ? length_ - consumed_ : 0;
    }

private:
    const uint8_t* body_ = nullptr;
    std::size_t length_ = 0;
    std::size_t consumed_ = 0;
    bool parsed_ = false;
    RtBodyHeader header_;
};

}  // namespace wire
}  // namespace obduck
