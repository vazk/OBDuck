// The RT plane body - the frozen fixed layout (D-066), and D-055's 16-slot bound.
//
// The numbers asserted here are the ones docs/14-wire-format.md states: a 16-signal
// single-group frame is 105 bytes, three groups carrying the same 16 signals are 113, and
// the group header is age_ms (2 B) + present (2 B) with the f32 array starting at offset 4.
// They are checked against bytes this code actually produced, including a real protected
// frame, rather than against arithmetic repeated from the document.
//
// There is no committed vector file for this class. Vector class 3 is "selected RT
// encode/decode", and MVP-PLAN.md step 4 has not chosen between nanopb and this layout, so
// committing one would freeze the bench's output before the bench ran. The byte-exact
// expectations live here instead.

#include "obduck/wire/rt.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/wire/frame.hpp"
#include "obduck/wire/net_header.hpp"

#include "obduck_test.hpp"

#include <cmath>
#include <cstring>
#include <limits>
#include <string>

using obduck::crypto::AeadKey;
using obduck::vectors::hex_from_bytes;
using obduck::wire::encode_rt_body;
using obduck::wire::MAX_PLAINTEXT_BYTES;
using obduck::wire::MAX_RT_GROUPS;
using obduck::wire::MAX_SLOTS_PER_TOPIC;
using obduck::wire::NetHeader;
using obduck::wire::open_frame;
using obduck::wire::OpenStatus;
using obduck::wire::Plane;
using obduck::wire::protect_frame;
using obduck::wire::ProtectStatus;
using obduck::wire::rt_body_bytes;
using obduck::wire::RT_AGE_STALE_UNKNOWN;
using obduck::wire::RT_BODY_HEADER_BYTES;
using obduck::wire::rt_frame_bytes;
using obduck::wire::rt_group_bytes;
using obduck::wire::RT_GROUP_HEADER_BYTES;
using obduck::wire::rt_present_count;
using obduck::wire::RT_PRESENT_ALL_SLOTS;
using obduck::wire::rt_slot_present;
using obduck::wire::RT_T_US_MAX;
using obduck::wire::RT_VALUE_BYTES;
using obduck::wire::RtBodyHeader;
using obduck::wire::RtDecodeStatus;
using obduck::wire::RtEncodeStatus;
using obduck::wire::RtGroup;
using obduck::wire::RtReader;

namespace {

// Test-only filler. Never a real key.
AeadKey test_key() {
    AeadKey key = {};
    for (std::size_t index = 0; index < key.size(); index = index + 1) {
        key[index] = static_cast<uint8_t>(0x40 + index);
    }
    return key;
}

NetHeader rt_header() {
    NetHeader header;
    header.dst = obduck::wire::ADDRESS_BROADCAST;
    header.src = 0x01;
    header.plane = static_cast<uint8_t>(Plane::RT);
    header.epoch = 7;
    header.counter = 1234;
    return header;
}

// A group holding every one of the topic's 16 slots.
RtGroup full_group(uint16_t age_ms, float first_value) {
    RtGroup group;
    group.age_ms = age_ms;
    group.present = RT_PRESENT_ALL_SLOTS;
    for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        group.values[slot] = first_value + static_cast<float>(slot);
    }
    return group;
}

bool same_bits(float left, float right) {
    uint32_t left_bits = 0;
    uint32_t right_bits = 0;
    std::memcpy(&left_bits, &left, sizeof(left_bits));
    std::memcpy(&right_bits, &right, sizeof(right_bits));
    return left_bits == right_bits;
}

}  // namespace

OBDUCK_TEST(a_topic_carries_sixteen_slots_and_present_is_exactly_that_wide) {
    // D-055. The bitmap narrowed from u32 to u16, so 16 is both the slot count and the
    // whole width of the field: there is no representable bit that is not a slot, and no
    // way to express slot 16.
    OBDUCK_CHECK_EQ(MAX_SLOTS_PER_TOPIC, static_cast<std::size_t>(16));
    OBDUCK_CHECK_EQ(sizeof(RtGroup::present), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(rt_present_count(RT_PRESENT_ALL_SLOTS), MAX_SLOTS_PER_TOPIC);

    for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        OBDUCK_CHECK(rt_slot_present(RT_PRESENT_ALL_SLOTS, slot));
    }
    // Slot 16 and above do not exist. A popcount loop still bounded at 32 would answer
    // differently here, and would then read values off the end of a group.
    OBDUCK_CHECK(!rt_slot_present(RT_PRESENT_ALL_SLOTS, MAX_SLOTS_PER_TOPIC));
    OBDUCK_CHECK(!rt_slot_present(RT_PRESENT_ALL_SLOTS, 31));

    // A full group is 4 bytes of header plus 16 f32, not 4 plus 32.
    OBDUCK_CHECK_EQ(rt_group_bytes(RT_PRESENT_ALL_SLOTS), static_cast<std::size_t>(68));
}

OBDUCK_TEST(the_group_header_is_four_bytes_and_the_values_start_at_offset_four) {
    RtBodyHeader header;
    header.dict_id = 0x0c;
    header.topic_id = 0x02;
    header.t_us = 0x0000112233445566ull;

    RtGroup group;
    group.age_ms = 0x0201;
    // Slots 0, 3 and 15: sparse, and the top bit of the narrowed field.
    group.present = static_cast<uint16_t>((1u << 0) | (1u << 3) | (1u << 15));
    group.values[0] = 1.0f;
    group.values[3] = -2.0f;
    group.values[15] = 0.5f;

    uint8_t body[MAX_PLAINTEXT_BYTES] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(encode_rt_body(header, &group, 1, body, sizeof(body), body_length) ==
                 RtEncodeStatus::OK);

    OBDUCK_CHECK_EQ(RT_BODY_HEADER_BYTES, static_cast<std::size_t>(9));
    OBDUCK_CHECK_EQ(RT_GROUP_HEADER_BYTES, static_cast<std::size_t>(4));
    OBDUCK_CHECK_EQ(body_length, static_cast<std::size_t>(9 + 4 + 12));

    // Byte for byte, little-endian throughout:
    //   dict_id 0c | topic_id 02 | t_us 665544332211 | n_groups 01
    //   age_ms 0x0201 -> 0102 | present 0x8009 -> 0980 | 1.0f | -2.0f | 0.5f
    OBDUCK_CHECK_EQ(hex_from_bytes(body, body_length),
                    std::string("0c02665544332211"
                                "01"
                                "01020980"
                                "0000803f"
                                "000000c0"
                                "0000003f"));

    // present is at offset 2 of the group and is two bytes wide. A u32 bitmap would have
    // put 8009 at the same place and then pushed every value four bytes later.
    OBDUCK_CHECK_EQ(static_cast<int>(body[RT_BODY_HEADER_BYTES + 2]), 0x09);
    OBDUCK_CHECK_EQ(static_cast<int>(body[RT_BODY_HEADER_BYTES + 3]), 0x80);
    OBDUCK_CHECK_EQ(static_cast<int>(body[RT_BODY_HEADER_BYTES + 4]), 0x00);
}

OBDUCK_TEST(a_sixteen_signal_single_group_frame_is_one_hundred_and_five_bytes) {
    // 12 header + 9 body header + 4 group header + 64 values + 16 tag.
    const RtGroup group = full_group(12, 100.0f);

    RtBodyHeader header;
    header.dict_id = 1;
    header.topic_id = 1;
    header.t_us = 123456789;

    uint8_t body[MAX_PLAINTEXT_BYTES] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(encode_rt_body(header, &group, 1, body, sizeof(body), body_length) ==
                 RtEncodeStatus::OK);
    OBDUCK_CHECK_EQ(body_length, static_cast<std::size_t>(9 + 4 + 64));
    OBDUCK_CHECK_EQ(body_length, rt_body_bytes(&group, 1));

    // The size helper and the encoder must agree, and both must agree with a frame that was
    // actually protected - the tag is not a number this test is free to assume.
    OBDUCK_CHECK_EQ(rt_frame_bytes(body_length), static_cast<std::size_t>(105));

    uint8_t frame[obduck::wire::MAX_FRAME_BYTES] = {};
    std::size_t frame_length = 0;
    OBDUCK_CHECK(protect_frame(test_key(), rt_header(), body, body_length, frame, sizeof(frame),
                               frame_length) == ProtectStatus::OK);
    OBDUCK_CHECK_EQ(frame_length, static_cast<std::size_t>(105));

    // Well inside the 250-byte ESP-NOW v1 broadcast budget.
    OBDUCK_CHECK(frame_length <= obduck::wire::MAX_FRAME_BYTES);
}

OBDUCK_TEST(three_groups_carrying_the_same_sixteen_signals_are_one_hundred_and_thirteen_bytes) {
    // The same 16 values split across three acquisition groups: two extra group headers,
    // so 105 + 8 = 113. The values are shared out 6/5/5.
    RtGroup groups[3];
    groups[0].age_ms = 4;
    groups[0].present = static_cast<uint16_t>(0x003Fu);  // slots 0-5
    groups[1].age_ms = 250;
    groups[1].present = static_cast<uint16_t>(0x07C0u);  // slots 6-10
    groups[2].age_ms = RT_AGE_STALE_UNKNOWN;
    groups[2].present = static_cast<uint16_t>(0xF800u);  // slots 11-15

    for (std::size_t index = 0; index < 3; index = index + 1) {
        for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
            groups[index].values[slot] = static_cast<float>(slot) * 1.5f;
        }
    }

    // Together they carry each of the 16 slots exactly once.
    OBDUCK_CHECK_EQ(rt_present_count(groups[0].present) + rt_present_count(groups[1].present) +
                        rt_present_count(groups[2].present),
                    MAX_SLOTS_PER_TOPIC);
    OBDUCK_CHECK_EQ(static_cast<int>(groups[0].present | groups[1].present | groups[2].present),
                    static_cast<int>(RT_PRESENT_ALL_SLOTS));

    RtBodyHeader header;
    header.dict_id = 1;
    header.topic_id = 1;
    header.t_us = 987654321;

    uint8_t body[MAX_PLAINTEXT_BYTES] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(encode_rt_body(header, groups, 3, body, sizeof(body), body_length) ==
                 RtEncodeStatus::OK);
    OBDUCK_CHECK_EQ(body_length, static_cast<std::size_t>(9 + (3 * 4) + 64));

    uint8_t frame[obduck::wire::MAX_FRAME_BYTES] = {};
    std::size_t frame_length = 0;
    OBDUCK_CHECK(protect_frame(test_key(), rt_header(), body, body_length, frame, sizeof(frame),
                               frame_length) == ProtectStatus::OK);
    OBDUCK_CHECK_EQ(frame_length, static_cast<std::size_t>(113));

    // Each extra group costs exactly the 4-byte header the document charges for it.
    OBDUCK_CHECK_EQ(frame_length, static_cast<std::size_t>(105 + (2 * RT_GROUP_HEADER_BYTES)));
}

OBDUCK_TEST(a_protected_rt_frame_opens_and_decodes_back_to_the_same_groups) {
    RtGroup groups[2];
    groups[0] = full_group(16, 3.25f);
    groups[1].age_ms = RT_AGE_STALE_UNKNOWN;
    groups[1].present = static_cast<uint16_t>((1u << 2) | (1u << 9));
    groups[1].values[2] = -0.125f;
    groups[1].values[9] = 4096.5f;

    RtBodyHeader header;
    header.dict_id = 0x2a;
    header.topic_id = 0x05;
    header.t_us = RT_T_US_MAX;

    uint8_t body[MAX_PLAINTEXT_BYTES] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(encode_rt_body(header, groups, 2, body, sizeof(body), body_length) ==
                 RtEncodeStatus::OK);

    uint8_t frame[obduck::wire::MAX_FRAME_BYTES] = {};
    std::size_t frame_length = 0;
    OBDUCK_CHECK(protect_frame(test_key(), rt_header(), body, body_length, frame, sizeof(frame),
                               frame_length) == ProtectStatus::OK);

    NetHeader opened_header;
    uint8_t opened_body[MAX_PLAINTEXT_BYTES] = {};
    std::size_t opened_length = 0;
    OBDUCK_CHECK(open_frame(test_key(), frame, frame_length, opened_header, opened_body,
                            sizeof(opened_body), opened_length) == OpenStatus::OK);
    OBDUCK_CHECK_EQ(opened_length, body_length);

    RtReader reader;
    OBDUCK_CHECK(reader.parse(opened_body, opened_length) == RtDecodeStatus::OK);
    OBDUCK_CHECK_EQ(static_cast<int>(reader.header().dict_id), 0x2a);
    OBDUCK_CHECK_EQ(static_cast<int>(reader.header().topic_id), 0x05);
    OBDUCK_CHECK_EQ(reader.header().t_us, RT_T_US_MAX);
    OBDUCK_CHECK_EQ(reader.group_count(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(reader.trailing_bytes(), static_cast<std::size_t>(0));

    for (std::size_t index = 0; index < 2; index = index + 1) {
        RtGroup decoded;
        OBDUCK_CHECK(reader.group_at(index, decoded));
        OBDUCK_CHECK_EQ(decoded.age_ms, groups[index].age_ms);
        OBDUCK_CHECK_EQ(decoded.present, groups[index].present);
        for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
            if (!rt_slot_present(decoded.present, slot)) {
                continue;
            }
            OBDUCK_CHECK(same_bits(decoded.values[slot], groups[index].values[slot]));
        }
    }

    // A group beyond n_groups is not silently empty.
    RtGroup missing;
    OBDUCK_CHECK(!reader.group_at(2, missing));
}

OBDUCK_TEST(every_float_edge_case_survives_the_round_trip_bit_for_bit) {
    // Vector class 4. NaN is the "no value" sentinel for a present slot whose acquisition
    // failed, so it has to arrive as NaN and not as a quietened or normalised something.
    const float edge_values[MAX_SLOTS_PER_TOPIC] = {
        0.0f,
        -0.0f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::denorm_min(),
        -std::numeric_limits<float>::denorm_min(),
        std::numeric_limits<float>::min(),
        std::numeric_limits<float>::max(),
        -std::numeric_limits<float>::max(),
        std::numeric_limits<float>::epsilon(),
        1.0f + std::numeric_limits<float>::epsilon(),
        16777216.0f,
        16777217.0f,
        -1.0f,
        3.4028235e38f};

    RtGroup group;
    group.age_ms = 0;
    group.present = RT_PRESENT_ALL_SLOTS;
    for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        group.values[slot] = edge_values[slot];
    }

    RtBodyHeader header;
    uint8_t body[MAX_PLAINTEXT_BYTES] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(encode_rt_body(header, &group, 1, body, sizeof(body), body_length) ==
                 RtEncodeStatus::OK);

    RtReader reader;
    OBDUCK_CHECK(reader.parse(body, body_length) == RtDecodeStatus::OK);

    RtGroup decoded;
    OBDUCK_CHECK(reader.group_at(0, decoded));
    for (std::size_t slot = 0; slot < MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        OBDUCK_CHECK(same_bits(decoded.values[slot], edge_values[slot]));
    }

    // Signed zero and NaN specifically, because == would call the first pair equal and the
    // second pair unequal.
    OBDUCK_CHECK(std::signbit(decoded.values[1]));
    OBDUCK_CHECK(!std::signbit(decoded.values[0]));
    OBDUCK_CHECK(std::isnan(decoded.values[2]));
}

OBDUCK_TEST(time_is_forty_eight_bits_and_crosses_the_thirty_two_bit_boundary_intact) {
    // Vector class 5. The earlier u32 microsecond field wrapped after 71 minutes.
    const uint64_t times[6] = {0,
                               0xFFFFFFFEull,
                               0xFFFFFFFFull,
                               0x100000000ull,
                               0x100000001ull,
                               RT_T_US_MAX};

    for (std::size_t index = 0; index < 6; index = index + 1) {
        RtBodyHeader header;
        header.t_us = times[index];

        uint8_t body[RT_BODY_HEADER_BYTES] = {};
        std::size_t body_length = 0;
        OBDUCK_CHECK(encode_rt_body(header, nullptr, 0, body, sizeof(body), body_length) ==
                     RtEncodeStatus::OK);
        OBDUCK_CHECK_EQ(body_length, RT_BODY_HEADER_BYTES);

        RtReader reader;
        OBDUCK_CHECK(reader.parse(body, body_length) == RtDecodeStatus::OK);
        OBDUCK_CHECK_EQ(reader.header().t_us, times[index]);
        OBDUCK_CHECK_EQ(reader.group_count(), static_cast<std::size_t>(0));
    }

    // 48 bits, so a 49th refuses rather than truncating into a time in the past.
    RtBodyHeader too_late;
    too_late.t_us = RT_T_US_MAX + 1;
    uint8_t body[RT_BODY_HEADER_BYTES] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(encode_rt_body(too_late, nullptr, 0, body, sizeof(body), body_length) ==
                 RtEncodeStatus::TIME_OUT_OF_RANGE);
    OBDUCK_CHECK_EQ(body_length, static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_group_that_promises_more_values_than_it_carries_is_refused) {
    // The silent-truncation case D-055 makes newly reachable: a receiver that trusted
    // n_groups or present without bounding them would read past the frame and render it.
    RtGroup group = full_group(5, 1.0f);

    RtBodyHeader header;
    uint8_t body[MAX_PLAINTEXT_BYTES] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(encode_rt_body(header, &group, 1, body, sizeof(body), body_length) ==
                 RtEncodeStatus::OK);

    // Every truncation of a valid body is refused, not partially accepted.
    for (std::size_t short_length = RT_BODY_HEADER_BYTES; short_length < body_length;
         short_length = short_length + 1) {
        RtReader reader;
        OBDUCK_CHECK(reader.parse(body, short_length) == RtDecodeStatus::TRUNCATED_GROUP);
        OBDUCK_CHECK(!reader.is_parsed());
        OBDUCK_CHECK_EQ(reader.group_count(), static_cast<std::size_t>(0));
    }

    // Shorter than the body header at all.
    for (std::size_t short_length = 0; short_length < RT_BODY_HEADER_BYTES;
         short_length = short_length + 1) {
        RtReader reader;
        OBDUCK_CHECK(reader.parse(body, short_length) == RtDecodeStatus::TOO_SHORT);
    }

    // n_groups claiming a group that is not there.
    uint8_t lying[RT_BODY_HEADER_BYTES] = {};
    std::size_t lying_length = 0;
    RtBodyHeader empty;
    OBDUCK_CHECK(encode_rt_body(empty, nullptr, 0, lying, sizeof(lying), lying_length) ==
                 RtEncodeStatus::OK);
    lying[8] = 1;
    RtReader reader;
    OBDUCK_CHECK(reader.parse(lying, lying_length) == RtDecodeStatus::TRUNCATED_GROUP);
}

OBDUCK_TEST(trailing_bytes_after_the_last_group_are_ignored_and_counted) {
    // D-053: a higher minor is accepted and what the receiver does not understand is
    // ignored. A backward-compatible addition within major 1 lands after the last declared
    // group, so this reader reports those bytes rather than refusing the frame.
    RtGroup group;
    group.age_ms = 8;
    group.present = static_cast<uint16_t>(1u << 4);
    group.values[4] = 42.0f;

    RtBodyHeader header;
    header.dict_id = 3;
    uint8_t body[MAX_PLAINTEXT_BYTES] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(encode_rt_body(header, &group, 1, body, sizeof(body), body_length) ==
                 RtEncodeStatus::OK);

    body[body_length + 0] = 0xAA;
    body[body_length + 1] = 0xBB;
    body[body_length + 2] = 0xCC;

    RtReader reader;
    OBDUCK_CHECK(reader.parse(body, body_length + 3) == RtDecodeStatus::OK);
    OBDUCK_CHECK_EQ(reader.consumed_bytes(), body_length);
    OBDUCK_CHECK_EQ(reader.trailing_bytes(), static_cast<std::size_t>(3));

    RtGroup decoded;
    OBDUCK_CHECK(reader.group_at(0, decoded));
    OBDUCK_CHECK_EQ(decoded.present, group.present);
    OBDUCK_CHECK(same_bits(decoded.values[4], 42.0f));
}

OBDUCK_TEST(an_empty_present_bitmap_is_a_four_byte_group_with_no_values) {
    RtGroup groups[2];
    groups[0].age_ms = RT_AGE_STALE_UNKNOWN;
    groups[0].present = 0;
    groups[0].values[0] = 99.0f;  // Not present, so it must not reach the wire.
    groups[1].age_ms = 1;
    groups[1].present = static_cast<uint16_t>(1u << 0);
    groups[1].values[0] = 7.0f;

    OBDUCK_CHECK_EQ(rt_group_bytes(0), RT_GROUP_HEADER_BYTES);

    RtBodyHeader header;
    uint8_t body[MAX_PLAINTEXT_BYTES] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(encode_rt_body(header, groups, 2, body, sizeof(body), body_length) ==
                 RtEncodeStatus::OK);
    OBDUCK_CHECK_EQ(body_length, static_cast<std::size_t>(9 + 4 + 4 + 4));

    //   dict_id 00 | topic_id 00 | t_us 000000000000 | n_groups 02
    //   age_ms ffff + present 0000  (no values)
    //   age_ms 0100 + present 0100  followed by 7.0f
    OBDUCK_CHECK_EQ(hex_from_bytes(body, body_length),
                    std::string("0000000000000000"
                                "02"
                                "ffff0000"
                                "01000100"
                                "0000e040"));

    RtReader reader;
    OBDUCK_CHECK(reader.parse(body, body_length) == RtDecodeStatus::OK);

    RtGroup decoded;
    OBDUCK_CHECK(reader.group_at(0, decoded));
    OBDUCK_CHECK_EQ(decoded.present, static_cast<uint16_t>(0));
    OBDUCK_CHECK_EQ(decoded.age_ms, RT_AGE_STALE_UNKNOWN);

    // The second group is still found at the right offset: an empty group is 4 bytes, not
    // 4 plus a slot array.
    OBDUCK_CHECK(reader.group_at(1, decoded));
    OBDUCK_CHECK(same_bits(decoded.values[0], 7.0f));
}

OBDUCK_TEST(an_encoder_refuses_what_it_cannot_publish_rather_than_truncating) {
    RtBodyHeader header;
    const RtGroup group = full_group(1, 0.0f);

    // A buffer one byte short.
    uint8_t tight[9 + 4 + 64 - 1] = {};
    std::size_t length = 0;
    OBDUCK_CHECK(encode_rt_body(header, &group, 1, tight, sizeof(tight), length) ==
                 RtEncodeStatus::OUTPUT_TOO_SMALL);
    OBDUCK_CHECK_EQ(length, static_cast<std::size_t>(0));

    // Null output, and a null group array with a nonzero count.
    OBDUCK_CHECK(encode_rt_body(header, &group, 1, nullptr, 100, length) ==
                 RtEncodeStatus::INVALID_ARGUMENT);
    uint8_t body[MAX_PLAINTEXT_BYTES] = {};
    OBDUCK_CHECK(encode_rt_body(header, nullptr, 1, body, sizeof(body), length) ==
                 RtEncodeStatus::INVALID_ARGUMENT);

    RtReader reader;
    OBDUCK_CHECK(reader.parse(nullptr, 20) == RtDecodeStatus::INVALID_ARGUMENT);
}

OBDUCK_TEST(a_body_larger_than_any_frame_this_system_carries_is_refused_where_it_is_built) {
    // 222 bytes of plaintext is the whole budget: 250 - 12 header - 16 tag. An empty group
    // costs 4 bytes, so (222 - 9) / 4 = 53 of them fit and the 54th does not.
    RtGroup groups[MAX_RT_GROUPS];
    for (std::size_t index = 0; index < MAX_RT_GROUPS; index = index + 1) {
        groups[index].age_ms = 0;
        groups[index].present = 0;
    }

    const std::size_t fits = (MAX_PLAINTEXT_BYTES - RT_BODY_HEADER_BYTES) / RT_GROUP_HEADER_BYTES;
    OBDUCK_CHECK_EQ(fits, static_cast<std::size_t>(53));

    uint8_t body[MAX_PLAINTEXT_BYTES] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(encode_rt_body(RtBodyHeader(), groups, fits, body, sizeof(body), body_length) ==
                 RtEncodeStatus::OK);
    OBDUCK_CHECK(body_length <= MAX_PLAINTEXT_BYTES);

    uint8_t oversized[512] = {};
    OBDUCK_CHECK(encode_rt_body(RtBodyHeader(), groups, fits + 1, oversized, sizeof(oversized),
                                body_length) == RtEncodeStatus::BODY_TOO_LARGE);
    OBDUCK_CHECK_EQ(body_length, static_cast<std::size_t>(0));

    // n_groups is a u8, so more than 255 groups cannot be expressed at all.
    OBDUCK_CHECK(encode_rt_body(RtBodyHeader(), groups, MAX_RT_GROUPS + 1, oversized,
                                sizeof(oversized), body_length) == RtEncodeStatus::TOO_MANY_GROUPS);
}

OBDUCK_TEST(values_are_written_in_ascending_slot_order_whatever_the_bitmap) {
    // "values in ascending slot order". A decoder and an encoder that disagreed about the
    // order would still round-trip through each other, so the order is asserted against
    // literal bytes.
    RtGroup group;
    group.age_ms = 0;
    group.present = static_cast<uint16_t>((1u << 15) | (1u << 7) | (1u << 1));
    group.values[1] = 1.0f;
    group.values[7] = 2.0f;
    group.values[15] = 3.0f;

    RtBodyHeader header;
    uint8_t body[MAX_PLAINTEXT_BYTES] = {};
    std::size_t body_length = 0;
    OBDUCK_CHECK(encode_rt_body(header, &group, 1, body, sizeof(body), body_length) ==
                 RtEncodeStatus::OK);

    const std::size_t values_at = RT_BODY_HEADER_BYTES + RT_GROUP_HEADER_BYTES;
    OBDUCK_CHECK_EQ(hex_from_bytes(body + values_at, 3 * RT_VALUE_BYTES),
                    std::string("0000803f"
                                "00000040"
                                "00004040"));
}
