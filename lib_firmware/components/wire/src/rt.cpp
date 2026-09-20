#include "obduck/wire/rt.hpp"

#include <cstring>

namespace obduck {
namespace wire {
namespace {

void store_u16(uint8_t* out, uint16_t value) {
    out[0] = static_cast<uint8_t>(value);
    out[1] = static_cast<uint8_t>(value >> 8);
}

uint16_t load_u16(const uint8_t* data) {
    return static_cast<uint16_t>(static_cast<uint16_t>(data[0]) |
                                 (static_cast<uint16_t>(data[1]) << 8));
}

void store_u48(uint8_t* out, uint64_t value) {
    for (std::size_t index = 0; index < 6; index = index + 1) {
        out[index] = static_cast<uint8_t>(value >> (8 * index));
    }
}

uint64_t load_u48(const uint8_t* data) {
    uint64_t value = 0;
    for (std::size_t index = 0; index < 6; index = index + 1) {
        value = value | (static_cast<uint64_t>(data[index]) << (8 * index));
    }
    return value;
}

// IEEE-754 binary32, little-endian. The bit pattern is moved through an integer with
// memcpy rather than reinterpreted, so NaN payloads and signed zero survive exactly and
// nothing depends on the compiler's float optimisation settings.
void store_f32(uint8_t* out, float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    out[0] = static_cast<uint8_t>(bits);
    out[1] = static_cast<uint8_t>(bits >> 8);
    out[2] = static_cast<uint8_t>(bits >> 16);
    out[3] = static_cast<uint8_t>(bits >> 24);
}

float load_f32(const uint8_t* data) {
    const uint32_t bits = static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
                          (static_cast<uint32_t>(data[2]) << 16) |
                          (static_cast<uint32_t>(data[3]) << 24);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

static_assert(sizeof(float) == RT_VALUE_BYTES, "RT values are IEEE-754 binary32");

}  // namespace

const char* rt_encode_status_name(RtEncodeStatus status) {
    switch (status) {
        case RtEncodeStatus::OK:
            return "OK";
        case RtEncodeStatus::INVALID_ARGUMENT:
            return "INVALID_ARGUMENT";
        case RtEncodeStatus::TOO_MANY_GROUPS:
            return "TOO_MANY_GROUPS";
        case RtEncodeStatus::TIME_OUT_OF_RANGE:
            return "TIME_OUT_OF_RANGE";
        case RtEncodeStatus::OUTPUT_TOO_SMALL:
            return "OUTPUT_TOO_SMALL";
        case RtEncodeStatus::BODY_TOO_LARGE:
            return "BODY_TOO_LARGE";
    }
    return "UNKNOWN";
}

const char* rt_decode_status_name(RtDecodeStatus status) {
    switch (status) {
        case RtDecodeStatus::OK:
            return "OK";
        case RtDecodeStatus::INVALID_ARGUMENT:
            return "INVALID_ARGUMENT";
        case RtDecodeStatus::TOO_SHORT:
            return "TOO_SHORT";
        case RtDecodeStatus::TRUNCATED_GROUP:
            return "TRUNCATED_GROUP";
    }
    return "UNKNOWN";
}

std::size_t rt_present_count(uint16_t present) {
    std::size_t count = 0;
    for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        if ((present & static_cast<uint16_t>(1u << slot)) != 0) {
            count = count + 1;
        }
    }
    return count;
}

bool rt_slot_present(uint16_t present, std::size_t slot) {
    if (slot >= MAX_SLOTS_PER_TOPIC) {
        return false;
    }
    return (present & static_cast<uint16_t>(1u << slot)) != 0;
}

std::size_t rt_group_bytes(uint16_t present) {
    return RT_GROUP_HEADER_BYTES + (rt_present_count(present) * RT_VALUE_BYTES);
}

std::size_t rt_body_bytes(const RtGroup* groups, std::size_t group_count) {
    if (groups == nullptr && group_count > 0) {
        return 0;
    }

    std::size_t total = RT_BODY_HEADER_BYTES;
    for (std::size_t index = 0; index < group_count; index = index + 1) {
        total = total + rt_group_bytes(groups[index].present);
    }
    return total;
}

RtEncodeStatus encode_rt_body(const RtBodyHeader& header, const RtGroup* groups,
                              std::size_t group_count, uint8_t* out, std::size_t capacity,
                              std::size_t& body_length_out) {
    body_length_out = 0;

    if (out == nullptr) {
        return RtEncodeStatus::INVALID_ARGUMENT;
    }
    if (groups == nullptr && group_count > 0) {
        return RtEncodeStatus::INVALID_ARGUMENT;
    }
    if (group_count > MAX_RT_GROUPS) {
        return RtEncodeStatus::TOO_MANY_GROUPS;
    }
    if (header.t_us > RT_T_US_MAX) {
        return RtEncodeStatus::TIME_OUT_OF_RANGE;
    }

    const std::size_t body_length = rt_body_bytes(groups, group_count);
    if (body_length > MAX_PLAINTEXT_BYTES) {
        // No link in this system can carry it, so building it silently and discovering that
        // at transmit time would only move the failure further from its cause.
        return RtEncodeStatus::BODY_TOO_LARGE;
    }
    if (capacity < body_length) {
        return RtEncodeStatus::OUTPUT_TOO_SMALL;
    }

    out[0] = header.dict_id;
    out[1] = header.topic_id;
    store_u48(out + 2, header.t_us);
    out[8] = static_cast<uint8_t>(group_count);

    std::size_t offset = RT_BODY_HEADER_BYTES;
    for (std::size_t index = 0; index < group_count; index = index + 1) {
        const RtGroup& group = groups[index];

        store_u16(out + offset, group.age_ms);
        store_u16(out + offset + 2, group.present);
        offset = offset + RT_GROUP_HEADER_BYTES;

        // Ascending slot order, and the loop is bounded by the slot count rather than by
        // the bitmap's storage type.
        for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
            if (!rt_slot_present(group.present, slot)) {
                continue;
            }
            store_f32(out + offset, group.values[slot]);
            offset = offset + RT_VALUE_BYTES;
        }
    }

    body_length_out = body_length;
    return RtEncodeStatus::OK;
}

RtDecodeStatus RtReader::parse(const uint8_t* body, std::size_t length) {
    body_ = nullptr;
    length_ = 0;
    consumed_ = 0;
    parsed_ = false;
    header_ = RtBodyHeader();

    if (body == nullptr) {
        return RtDecodeStatus::INVALID_ARGUMENT;
    }
    if (length < RT_BODY_HEADER_BYTES) {
        return RtDecodeStatus::TOO_SHORT;
    }

    RtBodyHeader header;
    header.dict_id = body[0];
    header.topic_id = body[1];
    header.t_us = load_u48(body + 2);
    header.group_count = body[8];

    // Walk every declared group before any accessor answers. A body that promises more than
    // it carries must fail here, not hand a renderer values that were never sent.
    std::size_t offset = RT_BODY_HEADER_BYTES;
    for (std::size_t index = 0; index < header.group_count; index = index + 1) {
        if (length - offset < RT_GROUP_HEADER_BYTES) {
            return RtDecodeStatus::TRUNCATED_GROUP;
        }
        const uint16_t present = load_u16(body + offset + 2);
        const std::size_t group_bytes = rt_group_bytes(present);
        if (length - offset < group_bytes) {
            return RtDecodeStatus::TRUNCATED_GROUP;
        }
        offset = offset + group_bytes;
    }

    body_ = body;
    length_ = length;
    consumed_ = offset;
    parsed_ = true;
    header_ = header;
    return RtDecodeStatus::OK;
}

bool RtReader::group_at(std::size_t index, RtGroup& group_out) const {
    group_out = RtGroup();

    if (!parsed_ || index >= header_.group_count) {
        return false;
    }

    // Groups are variable length, so the offset is walked rather than indexed. parse()
    // already proved every one of these steps is inside the body.
    std::size_t offset = RT_BODY_HEADER_BYTES;
    for (std::size_t step = 0; step < index; step = step + 1) {
        offset = offset + rt_group_bytes(load_u16(body_ + offset + 2));
    }

    group_out.age_ms = load_u16(body_ + offset);
    group_out.present = load_u16(body_ + offset + 2);
    offset = offset + RT_GROUP_HEADER_BYTES;

    for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        if (!rt_slot_present(group_out.present, slot)) {
            continue;
        }
        group_out.values[slot] = load_f32(body_ + offset);
        offset = offset + RT_VALUE_BYTES;
    }

    return true;
}

}  // namespace wire
}  // namespace obduck
