#include "obduck/bench/bench.hpp"

#include <cmath>
#include <cstring>
#include <limits>

namespace obduck {
namespace bench {

namespace {

struct ShapeEntry {
    Shape shape;
    const char* name;
};

const ShapeEntry SHAPES[SHAPE_COUNT] = {
    {Shape::TELEMETRY, "telemetry"},
    {Shape::ZERO, "zero"},
    {Shape::ONE, "one"},
    {Shape::EIGHT, "eight"},
    {Shape::SIXTEEN, "sixteen"},
    {Shape::SIXTEEN_THREE, "sixteen3"},
    {Shape::WORST, "worst"},
    {Shape::MAX_FRAME, "max"},
};

const uint16_t SIXTEEN_THREE_GROUPS[3] = {0x003F, 0x0FC0, 0xF000};
const uint16_t WORST_GROUPS[MAX_FRAME_GROUPS] = {0x0003, 0x000C, 0x0030, 0x00C0,
                                                 0x0300, 0x0C00, 0x3000, 0xC000};

void fill_group(uint64_t t_us, uint16_t present, uint16_t max_age_ms, wire::RtGroup& group) {
    group = wire::RtGroup();
    group.present = present;
    group.age_ms = expected_age(t_us, lowest_slot(present), max_age_ms);
    for (std::size_t slot = 0; slot < wire::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        if (wire::rt_slot_present(present, slot)) {
            group.values[slot] = expected_value(t_us, slot);
        }
    }
}

}  // namespace

bool is_bench_topic(uint8_t topic_id) {
    return topic_id == TOPIC_TELEMETRY || topic_id == TOPIC_SHAPES || topic_id == TOPIC_PROBE;
}

int declared_group_for(uint16_t present) {
    if (present == 0) {
        return -1;
    }
    for (std::size_t index = 0; index < TELEMETRY_GROUP_COUNT; index = index + 1) {
        const uint16_t members = TELEMETRY_GROUPS[index].members;
        if ((present & static_cast<uint16_t>(~members)) == 0) {
            return static_cast<int>(index);
        }
    }
    return -1;
}

const char* shape_name(Shape shape) {
    for (const ShapeEntry& entry : SHAPES) {
        if (entry.shape == shape) {
            return entry.name;
        }
    }
    return "unknown";
}

bool shape_from_name(const char* name, Shape& shape_out) {
    if (name == nullptr) {
        return false;
    }
    for (const ShapeEntry& entry : SHAPES) {
        if (std::strcmp(entry.name, name) == 0) {
            shape_out = entry.shape;
            return true;
        }
    }
    return false;
}

float expected_value(uint64_t t_us, std::size_t slot) {
    const uint64_t ms = t_us / 1000;
    // The special values, each on its own slot and its own period, so over a minute every
    // one of them crosses the radio many times.
    if (slot == 15 && ms % 97 == 0) {
        return std::numeric_limits<float>::quiet_NaN();
    }
    if (slot == 14 && ms % 89 == 0) {
        return std::numeric_limits<float>::infinity();
    }
    if (slot == 13 && ms % 83 == 0) {
        return -0.0f;
    }
    // Below 2^24 / 4, so the quarter steps are exact in binary32.
    return static_cast<float>(ms % 100000) + 0.25f * static_cast<float>(slot);
}

uint16_t expected_age(uint64_t t_us, std::size_t lowest, uint16_t max_age_ms) {
    if (lowest >= wire::MAX_SLOTS_PER_TOPIC || max_age_ms == 0) {
        return 0;
    }
    const uint64_t ms = t_us / 1000;
    if (lowest >= 12 && ms % 101 == 0) {
        return wire::RT_AGE_STALE_UNKNOWN;
    }
    // At most a quarter of the bound, so a group sent at 20 Hz or faster stays fresh between
    // its own frames and goes stale only when frames stop - which is what is being measured.
    return static_cast<uint16_t>((ms * (lowest + 1)) % (max_age_ms / 4u + 1u));
}

std::size_t lowest_slot(uint16_t present) {
    for (std::size_t slot = 0; slot < wire::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        if (wire::rt_slot_present(present, slot)) {
            return slot;
        }
    }
    return wire::MAX_SLOTS_PER_TOPIC;
}

void build_frame(Shape shape, uint64_t t_us, uint32_t frame_index, BuiltFrame& frame_out) {
    frame_out = BuiltFrame();
    frame_out.header.dict_id = DICT_ID;
    frame_out.header.topic_id = (shape == Shape::TELEMETRY) ? TOPIC_TELEMETRY : TOPIC_SHAPES;
    frame_out.header.t_us = t_us & wire::RT_T_US_MAX;
    const uint64_t stamped = frame_out.header.t_us;

    std::size_t count = 0;
    switch (shape) {
        case Shape::TELEMETRY:
            for (std::size_t index = 0; index < TELEMETRY_GROUP_COUNT; index = index + 1) {
                const DeclaredGroup& declared = TELEMETRY_GROUPS[index];
                if (frame_index % declared.every_n_frames != 0) {
                    continue;
                }
                fill_group(stamped, declared.members, declared.max_age_ms,
                           frame_out.groups[count]);
                count = count + 1;
            }
            break;
        case Shape::ZERO:
            break;
        case Shape::ONE:
            fill_group(stamped, 0x0001, SHAPE_MAX_AGE_MS, frame_out.groups[0]);
            count = 1;
            break;
        case Shape::EIGHT:
            fill_group(stamped, 0x5555, SHAPE_MAX_AGE_MS, frame_out.groups[0]);
            count = 1;
            break;
        case Shape::SIXTEEN:
            fill_group(stamped, wire::RT_PRESENT_ALL_SLOTS, SHAPE_MAX_AGE_MS, frame_out.groups[0]);
            count = 1;
            break;
        case Shape::SIXTEEN_THREE:
            for (std::size_t index = 0; index < 3; index = index + 1) {
                fill_group(stamped, SIXTEEN_THREE_GROUPS[index], SHAPE_MAX_AGE_MS,
                           frame_out.groups[index]);
            }
            count = 3;
            break;
        case Shape::WORST:
        case Shape::MAX_FRAME:
            for (std::size_t index = 0; index < MAX_FRAME_GROUPS; index = index + 1) {
                fill_group(stamped, WORST_GROUPS[index], SHAPE_MAX_AGE_MS,
                           frame_out.groups[index]);
            }
            count = MAX_FRAME_GROUPS;
            break;
    }
    frame_out.group_count = count;

    if (shape == Shape::MAX_FRAME) {
        const std::size_t groups_bytes = wire::rt_body_bytes(frame_out.groups, count);
        frame_out.trailing_bytes = wire::MAX_PLAINTEXT_BYTES - groups_bytes;
    }
}

bool encode_frame(const BuiltFrame& frame, uint8_t* body_out, std::size_t capacity,
                  std::size_t& length_out) {
    length_out = 0;
    wire::RtBodyHeader header = frame.header;
    std::size_t encoded = 0;
    if (wire::encode_rt_body(header, frame.groups, frame.group_count, body_out, capacity,
                             encoded) != wire::RtEncodeStatus::OK) {
        return false;
    }
    if (frame.trailing_bytes > capacity - encoded ||
        encoded + frame.trailing_bytes > wire::MAX_PLAINTEXT_BYTES) {
        return false;
    }
    std::memset(body_out + encoded, 0, frame.trailing_bytes);
    length_out = encoded + frame.trailing_bytes;
    return true;
}

void build_probe(uint8_t channel, uint32_t sequence, uint64_t t_us, BuiltFrame& frame_out) {
    frame_out = BuiltFrame();
    frame_out.header.dict_id = DICT_ID;
    frame_out.header.topic_id = TOPIC_PROBE;
    frame_out.header.t_us = t_us & wire::RT_T_US_MAX;
    frame_out.groups[0].age_ms = 0;
    frame_out.groups[0].present = 0x0003;
    frame_out.groups[0].values[0] = static_cast<float>(channel);
    frame_out.groups[0].values[1] = static_cast<float>(sequence & 0x00FFFFFFu);
    frame_out.group_count = 1;
}

void build_hello(uint64_t t_us, BuiltFrame& frame_out) {
    frame_out = BuiltFrame();
    frame_out.header.dict_id = DICT_ID;
    frame_out.header.topic_id = TOPIC_HELLO;
    frame_out.header.t_us = t_us & wire::RT_T_US_MAX;
    frame_out.group_count = 0;
}

}  // namespace bench
}  // namespace obduck
