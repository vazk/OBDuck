// The receive lanes of D-080: latest wins where a newer frame makes an older one worthless, first
// in first out where every frame matters, and no lane taking another's room.

#include "obduck/link/lane_queues.hpp"

#include "obduck_test.hpp"

#include <cstdint>

namespace {

using obduck::link::FileResult;
using obduck::link::LANE_CAPACITY;
using obduck::link::LaneQueues;
using obduck::link::LaneSpec;
using obduck::link::Received;
using obduck::link::WhenFull;

constexpr int LANE_LATEST = 0;
constexpr int LANE_FIFO = 1;
constexpr int LANE_OTHER = 2;

// Byte 0 names the lane; 0xFF is no lane at all.
int lane_from_first_byte(const uint8_t* payload, std::size_t length) {
    if (length == 0 || payload[0] == 0xFF) {
        return -1;
    }
    return payload[0];
}

Received frame(uint8_t lane, uint8_t tag, int64_t arrival_us) {
    Received item;
    item.frame.length = 2;
    item.frame.payload[0] = lane;
    item.frame.payload[1] = tag;
    item.arrival_us = arrival_us;
    return item;
}

bool configure_d080_shape(LaneQueues& queues) {
    const LaneSpec specs[] = {{4, WhenFull::DROP_OLDEST},
                              {16, WhenFull::REFUSE_NEWEST},
                              {4, WhenFull::DROP_OLDEST}};
    return queues.configure(specs, 3, &lane_from_first_byte);
}

}  // namespace

OBDUCK_TEST(an_unconfigured_link_keeps_one_fifo_of_16_that_refuses_the_newest) {
    LaneQueues queues;
    OBDUCK_CHECK_EQ(queues.lane_count(), static_cast<std::size_t>(1));
    for (int index = 0; index < 16; ++index) {
        OBDUCK_CHECK(queues.file(frame(7, static_cast<uint8_t>(index), index)) == FileResult::QUEUED);
    }
    OBDUCK_CHECK(queues.file(frame(7, 99, 99)) == FileResult::REFUSED_FULL);
    Received out;
    OBDUCK_CHECK(queues.take(out));
    OBDUCK_CHECK_EQ(static_cast<int>(out.frame.payload[1]), 0);
    OBDUCK_CHECK_EQ(queues.stats().lanes[0].refused, 1u);
}

OBDUCK_TEST(a_latest_wins_lane_keeps_the_newest_frames_and_drops_the_oldest) {
    LaneQueues queues;
    OBDUCK_CHECK(configure_d080_shape(queues));
    for (int index = 0; index < 6; ++index) {
        const FileResult result = queues.file(frame(LANE_LATEST, static_cast<uint8_t>(index), index));
        OBDUCK_CHECK(result == (index < 4 ? FileResult::QUEUED : FileResult::QUEUED_DROPPING_OLDEST));
    }
    OBDUCK_CHECK_EQ(queues.waiting(LANE_LATEST), static_cast<std::size_t>(4));
    OBDUCK_CHECK_EQ(queues.stats().lanes[LANE_LATEST].dropped_oldest, 2u);
    Received out;
    for (int expected = 2; expected < 6; ++expected) {
        OBDUCK_CHECK(queues.take(out));
        OBDUCK_CHECK_EQ(static_cast<int>(out.frame.payload[1]), expected);
    }
    OBDUCK_CHECK(!queues.take(out));
}

OBDUCK_TEST(a_fifo_lane_refuses_the_newcomer_and_keeps_its_order) {
    LaneQueues queues;
    OBDUCK_CHECK(configure_d080_shape(queues));
    for (int index = 0; index < 17; ++index) {
        const FileResult result = queues.file(frame(LANE_FIFO, static_cast<uint8_t>(index), index));
        OBDUCK_CHECK(result == (index < 16 ? FileResult::QUEUED : FileResult::REFUSED_FULL));
    }
    OBDUCK_CHECK_EQ(queues.stats().lanes[LANE_FIFO].refused, 1u);
    Received out;
    for (int expected = 0; expected < 16; ++expected) {
        OBDUCK_CHECK(queues.take(out));
        OBDUCK_CHECK_EQ(static_cast<int>(out.frame.payload[1]), expected);
    }
}

OBDUCK_TEST(a_flood_in_one_lane_never_takes_another_lanes_room) {
    LaneQueues queues;
    OBDUCK_CHECK(configure_d080_shape(queues));
    for (int index = 0; index < 3; ++index) {
        queues.file(frame(LANE_FIFO, static_cast<uint8_t>(index), index));
    }
    for (int index = 0; index < 100; ++index) {
        queues.file(frame(LANE_LATEST, static_cast<uint8_t>(index), 100 + index));
        queues.file(frame(LANE_OTHER, static_cast<uint8_t>(index), 100 + index));
    }
    OBDUCK_CHECK_EQ(queues.waiting(LANE_FIFO), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(queues.waiting(LANE_LATEST), static_cast<std::size_t>(4));
    OBDUCK_CHECK_EQ(queues.waiting(LANE_OTHER), static_cast<std::size_t>(4));
    OBDUCK_CHECK_EQ(queues.stats().lanes[LANE_FIFO].refused, 0u);
}

OBDUCK_TEST(frames_come_out_in_arrival_order_across_lanes) {
    LaneQueues queues;
    OBDUCK_CHECK(configure_d080_shape(queues));
    queues.file(frame(LANE_FIFO, 1, 30));
    queues.file(frame(LANE_LATEST, 2, 10));
    queues.file(frame(LANE_OTHER, 3, 20));
    queues.file(frame(LANE_FIFO, 4, 40));
    const int expected[] = {2, 3, 1, 4};
    Received out;
    for (const int tag : expected) {
        OBDUCK_CHECK(queues.take(out));
        OBDUCK_CHECK_EQ(static_cast<int>(out.frame.payload[1]), tag);
    }
    OBDUCK_CHECK_EQ(queues.waiting(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_frame_in_no_lane_is_dropped_and_counted) {
    LaneQueues queues;
    OBDUCK_CHECK(configure_d080_shape(queues));
    OBDUCK_CHECK(queues.file(frame(0xFF, 1, 1)) == FileResult::UNCLASSIFIED);
    OBDUCK_CHECK(queues.file(frame(3, 1, 1)) == FileResult::UNCLASSIFIED);
    OBDUCK_CHECK_EQ(queues.stats().unclassified, 2u);
    OBDUCK_CHECK_EQ(queues.waiting(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_configuration_that_does_not_fit_is_refused_and_changes_nothing) {
    LaneQueues queues;
    OBDUCK_CHECK(configure_d080_shape(queues));
    queues.file(frame(LANE_FIFO, 1, 1));

    const LaneSpec too_deep[] = {{LANE_CAPACITY, WhenFull::DROP_OLDEST}, {1, WhenFull::REFUSE_NEWEST}};
    const LaneSpec empty_lane[] = {{4, WhenFull::DROP_OLDEST}, {0, WhenFull::REFUSE_NEWEST}};
    const LaneSpec five[] = {{1, WhenFull::DROP_OLDEST}, {1, WhenFull::DROP_OLDEST},
                             {1, WhenFull::DROP_OLDEST}, {1, WhenFull::DROP_OLDEST},
                             {1, WhenFull::DROP_OLDEST}};
    OBDUCK_CHECK(!queues.configure(too_deep, 2, &lane_from_first_byte));
    OBDUCK_CHECK(!queues.configure(empty_lane, 2, &lane_from_first_byte));
    OBDUCK_CHECK(!queues.configure(five, 5, &lane_from_first_byte));
    OBDUCK_CHECK(!queues.configure(nullptr, 1, &lane_from_first_byte));

    OBDUCK_CHECK_EQ(queues.lane_count(), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(queues.waiting(LANE_FIFO), static_cast<std::size_t>(1));
}

OBDUCK_TEST(clearing_empties_every_lane_and_keeps_the_configuration) {
    LaneQueues queues;
    OBDUCK_CHECK(configure_d080_shape(queues));
    queues.file(frame(LANE_FIFO, 1, 1));
    queues.file(frame(LANE_LATEST, 2, 2));
    queues.clear();
    OBDUCK_CHECK_EQ(queues.waiting(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(queues.lane_count(), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(queues.stats().lanes[LANE_FIFO].queued, 1u);
    queues.file(frame(LANE_FIFO, 3, 3));
    Received out;
    OBDUCK_CHECK(queues.take(out));
    OBDUCK_CHECK_EQ(static_cast<int>(out.frame.payload[1]), 3);
}
