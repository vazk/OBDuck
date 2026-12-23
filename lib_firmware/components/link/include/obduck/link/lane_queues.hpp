#pragma once

// Received frames waiting for the task that owns the radio, in lanes.
//
// D-080: a link's receive callback files each frame into a lane, and each lane has its own
// depth and its own policy when full. A latest-wins lane drops its oldest frame for the
// newcomer. A FIFO lane refuses the newcomer and counts it, so nothing filed in another lane
// can take its room.
//
// The lanes know nothing about planes. Which lane a frame belongs in is a Classifier the layer
// above supplies (radio_session::lane_for), because a link carries opaque bytes (link.hpp). A
// link given no classifier keeps one FIFO lane of 16, which is what every link did before
// D-080.
//
// Not thread-safe by itself. A device link guards file() and take() with one short critical
// section, the producer being the radio driver's task; host tests call them from one thread.
//
// Fixed storage: LANE_CAPACITY frames in all, shared out by the lanes' depths. Nothing
// allocates.

#include "obduck/link/link.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace link {

constexpr std::size_t MAX_LANES = 4;
constexpr std::size_t LANE_CAPACITY = 24;
constexpr std::size_t DEFAULT_LANE_DEPTH = 16;

enum class WhenFull : uint8_t {
    // Latest wins: the oldest waiting frame goes, the newcomer is kept.
    DROP_OLDEST = 0,
    // First in, first out: the newcomer is refused and counted.
    REFUSE_NEWEST = 1
};

struct LaneSpec {
    std::size_t depth = 0;
    WhenFull when_full = WhenFull::REFUSE_NEWEST;
};

// A received frame and what the radio said about it.
struct Received {
    Frame frame;
    // When the frame arrived, on the device's monotonic clock. For measurement.
    int64_t arrival_us = 0;
    int32_t rssi = 0;
    int32_t noise_floor = 0;
};

// The lane a frame belongs in, or a negative value to drop it as not this system's.
using Classifier = int (*)(const uint8_t* payload, std::size_t length);

enum class FileResult : uint8_t {
    QUEUED = 0,
    // Queued, and the lane's oldest frame dropped to make room.
    QUEUED_DROPPING_OLDEST = 1,
    // The lane was full and refuses newcomers: the frame was not queued.
    REFUSED_FULL = 2,
    // The classifier placed it in no lane.
    UNCLASSIFIED = 3
};

struct LaneStats {
    uint32_t queued = 0;
    uint32_t dropped_oldest = 0;
    uint32_t refused = 0;
    uint32_t taken = 0;
};

struct LaneQueueStats {
    LaneStats lanes[MAX_LANES];
    uint32_t unclassified = 0;
};

class LaneQueues {
public:
    // One FIFO lane of DEFAULT_LANE_DEPTH and no classifier.
    LaneQueues();

    LaneQueues(const LaneQueues& other) = delete;
    LaneQueues& operator=(const LaneQueues& other) = delete;

    // Replaces the lanes and empties them. False, with nothing changed, when there are no
    // lanes or more than MAX_LANES, a lane has depth 0, or the depths need more than
    // LANE_CAPACITY frames. A null classifier files every frame in lane 0.
    bool configure(const LaneSpec* specs, std::size_t lane_count, Classifier classifier);

    FileResult file(const Received& item);

    // The waiting frame that arrived first, across every lane. False when none waits.
    bool take(Received& out);

    std::size_t lane_count() const {
        return lane_count_;
    }

    std::size_t waiting() const;
    std::size_t waiting(std::size_t lane) const;

    // Empties every lane, as a restart does. The configuration and the counters stay.
    void clear();

    const LaneQueueStats& stats() const {
        return stats_;
    }

    void reset_stats() {
        stats_ = LaneQueueStats();
    }

private:
    struct Lane {
        std::size_t base = 0;
        std::size_t depth = 0;
        std::size_t head = 0;
        std::size_t count = 0;
        WhenFull when_full = WhenFull::REFUSE_NEWEST;
    };

    Lane lanes_[MAX_LANES];
    std::size_t lane_count_ = 0;
    Classifier classifier_ = nullptr;
    Received items_[LANE_CAPACITY];
    LaneQueueStats stats_;
};

}  // namespace link
}  // namespace obduck
