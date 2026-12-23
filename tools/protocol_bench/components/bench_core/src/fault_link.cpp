#include "obduck/bench/fault_link.hpp"

#include <cstring>

namespace obduck {
namespace bench {

namespace {

struct ModeEntry {
    FaultMode mode;
    const char* name;
};

const ModeEntry MODES[] = {
    {FaultMode::NONE, "none"},         {FaultMode::DROP, "drop"},
    {FaultMode::CORRUPT, "corrupt"},   {FaultMode::DUPLICATE, "duplicate"},
    {FaultMode::REPLAY, "replay"},     {FaultMode::STALE, "stale"},
};

}  // namespace

const char* fault_mode_name(FaultMode mode) {
    for (const ModeEntry& entry : MODES) {
        if (entry.mode == mode) {
            return entry.name;
        }
    }
    return "unknown";
}

bool fault_mode_from_name(const char* name, FaultMode& mode_out) {
    if (name == nullptr) {
        return false;
    }
    for (const ModeEntry& entry : MODES) {
        if (std::strcmp(entry.name, name) == 0) {
            mode_out = entry.mode;
            return true;
        }
    }
    return false;
}

void FaultLink::set_mode(FaultMode mode, uint32_t every) {
    mode_ = mode;
    every_ = (every == 0) ? 1 : every;
}

void FaultLink::arm_stale_capture() {
    stale_armed_ = true;
}

void FaultLink::store(Stored& slot, const link::Address& destination, const uint8_t* payload,
                      std::size_t length) {
    slot.destination = destination;
    slot.length = length;
    std::memcpy(slot.bytes, payload, length);
}

link::Status FaultLink::resend(const Stored& slot) {
    return inner_.send(slot.destination, slot.bytes, slot.length);
}

link::Status FaultLink::send(const link::Address& destination, const uint8_t* payload,
                             std::size_t length) {
    if (payload == nullptr || length == 0 || length > link::LINK_MAX_PAYLOAD_BYTES) {
        return inner_.send(destination, payload, length);
    }

    counters_.frames = counters_.frames + 1;
    const bool due = (mode_ != FaultMode::NONE) && (counters_.frames % every_ == 0);

    if (stale_armed_) {
        store(stale_, destination, payload, length);
        has_stale_ = true;
        stale_armed_ = false;
    }

    link::Status status = link::Status::OK;
    if (due && mode_ == FaultMode::DROP) {
        // Reported as sent: the session spent the counter, and the receiver should see the
        // gap a lost frame leaves.
        counters_.dropped = counters_.dropped + 1;
    } else if (due && mode_ == FaultMode::CORRUPT) {
        std::memcpy(scratch_, payload, length);
        // Walks the whole frame over successive faults: header, ciphertext and tag.
        const std::size_t position = (counters_.corrupted * 7u) % length;
        scratch_[position] = static_cast<uint8_t>(scratch_[position] ^ 0x5a);
        counters_.corrupted = counters_.corrupted + 1;
        status = inner_.send(destination, scratch_, length);
    } else {
        status = inner_.send(destination, payload, length);
        if (due && mode_ == FaultMode::DUPLICATE) {
            inner_.send(destination, payload, length);
            counters_.duplicated = counters_.duplicated + 1;
        }
    }

    if (due && mode_ == FaultMode::REPLAY) {
        if (has_previous_) {
            resend(previous_);
            counters_.replayed_recent = counters_.replayed_recent + 1;
        }
        if (has_old_ && old_age_ >= REPLAY_DEPTH_FRAMES) {
            resend(old_);
            counters_.replayed_old = counters_.replayed_old + 1;
        }
    }
    if (due && mode_ == FaultMode::STALE && has_stale_) {
        resend(stale_);
        counters_.stale_sent = counters_.stale_sent + 1;
    }

    // History for REPLAY: the frame just sent, and one refreshed every 100 frames so that it
    // is always between 80 and 180 frames old once it exists.
    store(previous_, destination, payload, length);
    has_previous_ = true;
    old_age_ = old_age_ + 1;
    if (!has_old_ || old_age_ >= REPLAY_DEPTH_FRAMES + 100) {
        store(old_, destination, payload, length);
        has_old_ = true;
        old_age_ = 0;
    }
    return status;
}

}  // namespace bench
}  // namespace obduck
