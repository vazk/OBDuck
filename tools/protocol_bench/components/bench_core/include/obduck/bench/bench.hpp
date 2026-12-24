#pragma once

// The protocol bench's fixed configuration and the RT content it publishes.
//
// Test equipment, not a product (rollout/PROTOCOL-BENCH.md). Board 1 runs role A, the Hub
// candidate: it publishes RT and beacons. Board 2 runs role B, the future Bridge: it
// receives, validates and reports. Everything here is deterministic on purpose. Role B
// recomputes every value and every age from the frame's own `t_us`, so a value that arrives
// changed - by a codec bug, a buffer overrun, anything - is counted, not just a frame that
// fails to arrive.

#include "obduck/wire/rt.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bench {

// docs/11-addressing-and-roles.md: the Hub is 0x01 and device B starts at 0x10.
constexpr uint8_t ADDRESS_A = 0x01;
constexpr uint8_t ADDRESS_B = 0x10;

// The bench's session-bound dictionary identifier, bound to the dictionary hash its
// ProjectBeacon carries. A frame under any other dict_id is a binding error.
constexpr uint8_t DICT_ID = 1;

// Topic 1 is the multi-rate telemetry stream whose groups role B tracks for freshness.
// Topic 2 carries the size shapes, whose grouping exists only to measure frame sizes.
// Topic 0xF0 carries channel pre-screen probes. Topic 0xF1 is role B's hello, which role A
// reads only for the MAC it came from.
constexpr uint8_t TOPIC_TELEMETRY = 1;
constexpr uint8_t TOPIC_SHAPES = 2;
constexpr uint8_t TOPIC_PROBE = 0xF0;
constexpr uint8_t TOPIC_HELLO = 0xF1;

// Role B broadcasts a hello this often, so role A learns B's MAC soon after either boots.
constexpr uint64_t HELLO_PERIOD_US = 1000000;

bool is_bench_topic(uint8_t topic_id);

// The telemetry topic's declared acquisition groups: the bench dictionary. A fast group in
// every frame, a medium group every third, a slow group every fifteenth - the multi-rate
// arrangement D-063 describes, where the sender emits only the groups due.
struct DeclaredGroup {
    uint16_t members;
    uint16_t max_age_ms;
    uint32_t every_n_frames;
};

constexpr std::size_t TELEMETRY_GROUP_COUNT = 3;
constexpr DeclaredGroup TELEMETRY_GROUPS[TELEMETRY_GROUP_COUNT] = {
    {0x003F, 100, 1},
    {0x0FC0, 500, 3},
    {0xF000, 2000, 15},
};

// The declared group whose members include every slot in `present`, or -1. D-063: a wire
// group is identified by membership.
int declared_group_for(uint16_t present);

// The age bound the shapes topic uses for every group.
constexpr uint16_t SHAPE_MAX_AGE_MS = 50;

enum class Shape : uint8_t {
    // Topic 1, the multi-rate stream above.
    TELEMETRY = 0,
    // Topic 2. No groups: the smallest RT frame, 37 bytes.
    ZERO = 1,
    // One value.
    ONE = 2,
    // Eight values, every other slot: a sparse bitmap.
    EIGHT = 3,
    // Sixteen values in one group: docs/14's 105-byte frame.
    SIXTEEN = 4,
    // Sixteen values in three groups: docs/14's 113-byte frame.
    SIXTEEN_THREE = 5,
    // Sixteen values in eight groups, the v1 dictionary's group limit: 133 bytes.
    WORST = 6,
    // WORST plus trailing bytes up to ESP-NOW v1's 250-byte ceiling. A later minor may add
    // bytes after the last group (D-053), and this is the radio's largest frame.
    MAX_FRAME = 7
};

constexpr std::size_t SHAPE_COUNT = 8;

const char* shape_name(Shape shape);
bool shape_from_name(const char* name, Shape& shape_out);

// What role B expects in slot `slot` of a frame stamped `t_us`. Mostly a ramp, with NaN,
// +Inf and -0.0 at fixed instants so the special values cross the radio too.
float expected_value(uint64_t t_us, std::size_t slot);

// What role B expects as the age of a group whose lowest slot is `lowest_slot`: at most a
// quarter of `max_age_ms`. The slow group reports 0xFFFF, stale or unknown, at fixed
// instants, so the sentinel crosses the radio too.
uint16_t expected_age(uint64_t t_us, std::size_t lowest_slot, uint16_t max_age_ms);

// The lowest slot present, or MAX_SLOTS_PER_TOPIC for an empty bitmap.
std::size_t lowest_slot(uint16_t present);

constexpr std::size_t MAX_FRAME_GROUPS = 8;

struct BuiltFrame {
    wire::RtBodyHeader header;
    wire::RtGroup groups[MAX_FRAME_GROUPS];
    std::size_t group_count = 0;
    // Zero bytes appended after the last group.
    std::size_t trailing_bytes = 0;
};

// The frame role A sends as frame number `frame_index` at time `t_us`.
void build_frame(Shape shape, uint64_t t_us, uint32_t frame_index, BuiltFrame& frame_out);

// Encodes a built frame, trailing bytes included. False when it does not fit.
bool encode_frame(const BuiltFrame& frame, uint8_t* body_out, std::size_t capacity,
                  std::size_t& length_out);

// A channel pre-screen probe: topic 0xF0, slot 0 the channel, slot 1 the probe's sequence
// number on that channel. Values carried as floats are exact up to 2^24.
void build_probe(uint8_t channel, uint32_t sequence, uint64_t t_us, BuiltFrame& frame_out);

// Role B's hello: topic 0xF1 and no groups, the smallest RT frame. Role A pairs with role B,
// and needs B's MAC for it, which only a frame B sends can give: B otherwise sends nothing
// until a ctl stream, and a ctl frame cannot reach A before A holds B as a peer. Under the
// broadcast key, so A's session authenticates it before A reads its source.
void build_hello(uint64_t t_us, BuiltFrame& frame_out);

}  // namespace bench
}  // namespace obduck
