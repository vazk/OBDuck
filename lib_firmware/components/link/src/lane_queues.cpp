#include "obduck/link/lane_queues.hpp"

namespace obduck {
namespace link {

LaneQueues::LaneQueues() {
    LaneSpec single;
    single.depth = DEFAULT_LANE_DEPTH;
    single.when_full = WhenFull::REFUSE_NEWEST;
    configure(&single, 1, nullptr);
}

bool LaneQueues::configure(const LaneSpec* specs, std::size_t lane_count, Classifier classifier) {
    if (specs == nullptr || lane_count == 0 || lane_count > MAX_LANES) {
        return false;
    }
    std::size_t total = 0;
    for (std::size_t index = 0; index < lane_count; ++index) {
        if (specs[index].depth == 0) {
            return false;
        }
        total = total + specs[index].depth;
    }
    if (total > LANE_CAPACITY) {
        return false;
    }

    std::size_t base = 0;
    for (std::size_t index = 0; index < MAX_LANES; ++index) {
        lanes_[index] = Lane();
        if (index < lane_count) {
            lanes_[index].base = base;
            lanes_[index].depth = specs[index].depth;
            lanes_[index].when_full = specs[index].when_full;
            base = base + specs[index].depth;
        }
    }
    lane_count_ = lane_count;
    classifier_ = classifier;
    return true;
}

FileResult LaneQueues::file(const Received& item) {
    const int chosen =
        classifier_ == nullptr ? 0 : classifier_(item.frame.payload.data(), item.frame.length);
    if (chosen < 0 || static_cast<std::size_t>(chosen) >= lane_count_) {
        stats_.unclassified = stats_.unclassified + 1;
        return FileResult::UNCLASSIFIED;
    }
    Lane& lane = lanes_[chosen];
    LaneStats& counters = stats_.lanes[chosen];

    if (lane.count < lane.depth) {
        items_[lane.base + (lane.head + lane.count) % lane.depth] = item;
        lane.count = lane.count + 1;
        counters.queued = counters.queued + 1;
        return FileResult::QUEUED;
    }
    if (lane.when_full == WhenFull::REFUSE_NEWEST) {
        counters.refused = counters.refused + 1;
        return FileResult::REFUSED_FULL;
    }
    // Full and latest-wins: the slot at the head holds the oldest frame, and with the ring
    // full it is also where the next one goes. Overwrite it and move the head on.
    items_[lane.base + lane.head] = item;
    lane.head = (lane.head + 1) % lane.depth;
    counters.queued = counters.queued + 1;
    counters.dropped_oldest = counters.dropped_oldest + 1;
    return FileResult::QUEUED_DROPPING_OLDEST;
}

bool LaneQueues::take(Received& out) {
    std::size_t chosen = MAX_LANES;
    for (std::size_t index = 0; index < lane_count_; ++index) {
        const Lane& lane = lanes_[index];
        if (lane.count == 0) {
            continue;
        }
        if (chosen == MAX_LANES || items_[lane.base + lane.head].arrival_us <
                                       items_[lanes_[chosen].base + lanes_[chosen].head].arrival_us) {
            chosen = index;
        }
    }
    if (chosen == MAX_LANES) {
        return false;
    }
    Lane& lane = lanes_[chosen];
    out = items_[lane.base + lane.head];
    lane.head = (lane.head + 1) % lane.depth;
    lane.count = lane.count - 1;
    stats_.lanes[chosen].taken = stats_.lanes[chosen].taken + 1;
    return true;
}

std::size_t LaneQueues::waiting() const {
    std::size_t total = 0;
    for (std::size_t index = 0; index < lane_count_; ++index) {
        total = total + lanes_[index].count;
    }
    return total;
}

std::size_t LaneQueues::waiting(std::size_t lane) const {
    return lane < lane_count_ ? lanes_[lane].count : 0;
}

void LaneQueues::clear() {
    for (std::size_t index = 0; index < lane_count_; ++index) {
        lanes_[index].head = 0;
        lanes_[index].count = 0;
    }
}

}  // namespace link
}  // namespace obduck
