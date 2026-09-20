#include "obduck/wire/replay.hpp"

namespace obduck {
namespace wire {
namespace {

// Bit k of the bitmap records counter (highest - 1 - k), so a counter `delta` below the
// highest lives at bit (delta - 1) and the window covers deltas 1 through 64.
bool window_contains(uint64_t bitmap, uint32_t delta) {
    return (bitmap & (static_cast<uint64_t>(1) << (delta - 1))) != 0;
}

uint64_t window_after_advance(uint64_t bitmap, uint32_t shift) {
    if (shift < REPLAY_WINDOW_BITS) {
        // Everything already recorded moves down by `shift`, and the previous highest
        // becomes a recorded value at delta `shift`.
        return (bitmap << shift) | (static_cast<uint64_t>(1) << (shift - 1));
    }
    if (shift == REPLAY_WINDOW_BITS) {
        // The previous highest is exactly at the far edge; everything else falls out.
        return static_cast<uint64_t>(1) << (REPLAY_WINDOW_BITS - 1);
    }
    // The jump is larger than the window, so nothing previously recorded is still
    // representable.
    return 0;
}

}  // namespace

const char* replay_verdict_name(ReplayVerdict verdict) {
    switch (verdict) {
        case ReplayVerdict::ACCEPT:
            return "ACCEPT";
        case ReplayVerdict::REJECT_STALE_EPOCH:
            return "REJECT_STALE_EPOCH";
        case ReplayVerdict::REJECT_DUPLICATE:
            return "REJECT_DUPLICATE";
        case ReplayVerdict::REJECT_BELOW_WINDOW:
            return "REJECT_BELOW_WINDOW";
    }
    return "UNKNOWN";
}

void ReplayWindow::reset() {
    has_state_ = false;
    highest_epoch_ = 0;
    highest_counter_ = 0;
    bitmap_ = 0;
}

ReplayVerdict ReplayWindow::check(uint16_t epoch, uint32_t counter) const {
    if (!has_state_) {
        return ReplayVerdict::ACCEPT;
    }

    if (epoch < highest_epoch_) {
        return ReplayVerdict::REJECT_STALE_EPOCH;
    }
    if (epoch > highest_epoch_) {
        // A higher epoch is always a newer boot or key generation from that sender, and its
        // counter space is independent. The window starts again.
        return ReplayVerdict::ACCEPT;
    }

    if (counter > highest_counter_) {
        return ReplayVerdict::ACCEPT;
    }
    if (counter == highest_counter_) {
        return ReplayVerdict::REJECT_DUPLICATE;
    }

    const uint32_t delta = highest_counter_ - counter;
    if (delta > REPLAY_WINDOW_BITS) {
        return ReplayVerdict::REJECT_BELOW_WINDOW;
    }
    if (window_contains(bitmap_, delta)) {
        return ReplayVerdict::REJECT_DUPLICATE;
    }
    return ReplayVerdict::ACCEPT;
}

ReplayVerdict ReplayWindow::check_and_update(uint16_t epoch, uint32_t counter) {
    const ReplayVerdict verdict = check(epoch, counter);
    if (verdict != ReplayVerdict::ACCEPT) {
        // A rejected frame changes nothing. Otherwise a forged high counter would push the
        // window past every legitimate frame still in flight.
        return verdict;
    }

    if (!has_state_ || epoch > highest_epoch_) {
        has_state_ = true;
        highest_epoch_ = epoch;
        highest_counter_ = counter;
        bitmap_ = 0;
        return ReplayVerdict::ACCEPT;
    }

    if (counter > highest_counter_) {
        bitmap_ = window_after_advance(bitmap_, counter - highest_counter_);
        highest_counter_ = counter;
        return ReplayVerdict::ACCEPT;
    }

    // Inside the window and not previously seen: record it without moving the highest.
    const uint32_t delta = highest_counter_ - counter;
    bitmap_ = bitmap_ | (static_cast<uint64_t>(1) << (delta - 1));
    return ReplayVerdict::ACCEPT;
}

ReplayVerdict ReplayTable::check_and_update(uint8_t src, uint16_t epoch, uint32_t counter) {
    return windows_[src].check_and_update(epoch, counter);
}

ReplayVerdict ReplayTable::check(uint8_t src, uint16_t epoch, uint32_t counter) const {
    return windows_[src].check(epoch, counter);
}

void ReplayTable::reset() {
    for (std::size_t index = 0; index < SENDER_CAPACITY; index = index + 1) {
        windows_[index].reset();
    }
}

void ReplayTable::reset(uint8_t src) {
    windows_[src].reset();
}

}  // namespace wire
}  // namespace obduck
