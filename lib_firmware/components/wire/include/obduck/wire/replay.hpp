#pragma once

// Replay protection.
//
// Normative: docs/14-wire-format.md - "receivers keep, per src, the highest (epoch,
// counter) seen plus a 64-bit sliding bitmap below it. Lower epoch -> reject. Same epoch,
// counter already seen or below the window -> reject."
//
// The window exists because rt is a lossy broadcast that arrives out of order: a strict
// "counter must increase" rule would drop legitimate reordered frames, and no rule at all
// would accept a captured frame replayed a second later.
//
// The table is indexed directly by the one-byte src, so there is no eviction policy, no
// "table full" failure mode and no lookup that a flood of forged source addresses can make
// slow. It costs a fixed 256 * sizeof(ReplayWindow) bytes of state and allocates nothing.

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace wire {

constexpr std::size_t REPLAY_WINDOW_BITS = 64;

enum class ReplayVerdict : uint8_t {
    ACCEPT = 0,
    // The sender's epoch is below the highest epoch seen from it. Always a replay or a
    // rollback: an epoch never decreases for a given src.
    REJECT_STALE_EPOCH = 1,
    // Same epoch, and this counter is the current highest or is a bit already set in the
    // window.
    REJECT_DUPLICATE = 2,
    // Same epoch, and this counter is more than REPLAY_WINDOW_BITS below the highest, so
    // the window can no longer prove it was not seen. Fail closed.
    REJECT_BELOW_WINDOW = 3
};

const char* replay_verdict_name(ReplayVerdict verdict);

// State for one sender.
class ReplayWindow {
public:
    ReplayWindow() = default;

    // Accepts or rejects (epoch, counter) and, on accept, records it. A rejected value
    // never changes the state - a forged frame must not be able to move the window.
    ReplayVerdict check_and_update(uint16_t epoch, uint32_t counter);

    // Evaluates without recording, for a caller that wants to filter before authenticating.
    // A frame must not update the window until its tag verifies, or an attacker moves the
    // window with garbage.
    ReplayVerdict check(uint16_t epoch, uint32_t counter) const;

    void reset();

    bool has_state() const {
        return has_state_;
    }

    uint16_t highest_epoch() const {
        return highest_epoch_;
    }

    uint32_t highest_counter() const {
        return highest_counter_;
    }

    // Bit k is set when counter (highest_counter - 1 - k) has been seen.
    uint64_t bitmap() const {
        return bitmap_;
    }

private:
    bool has_state_ = false;
    uint16_t highest_epoch_ = 0;
    uint32_t highest_counter_ = 0;
    uint64_t bitmap_ = 0;
};

// One window per one-byte logical source address.
class ReplayTable {
public:
    ReplayTable() = default;

    ReplayVerdict check_and_update(uint8_t src, uint16_t epoch, uint32_t counter);
    ReplayVerdict check(uint8_t src, uint16_t epoch, uint32_t counter) const;

    void reset();
    void reset(uint8_t src);

    const ReplayWindow& window_for(uint8_t src) const {
        return windows_[src];
    }

    static constexpr std::size_t SENDER_CAPACITY = 256;

private:
    ReplayWindow windows_[SENDER_CAPACITY];
};

}  // namespace wire
}  // namespace obduck
