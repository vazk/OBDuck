#include "obduck/wire/nonce.hpp"

namespace obduck {
namespace wire {

const char* sequencer_status_name(SequencerStatus status) {
    switch (status) {
        case SequencerStatus::OK:
            return "OK";
        case SequencerStatus::NOT_STARTED:
            return "NOT_STARTED";
        case SequencerStatus::EPOCH_EXHAUSTED:
            return "EPOCH_EXHAUSTED";
        case SequencerStatus::PERSIST_FAILED:
            return "PERSIST_FAILED";
        case SequencerStatus::LOAD_FAILED:
            return "LOAD_FAILED";
    }
    return "UNKNOWN";
}

const char* epoch_load_name(EpochLoad load) {
    switch (load) {
        case EpochLoad::FOUND:
            return "FOUND";
        case EpochLoad::NOT_FOUND:
            return "NOT_FOUND";
        case EpochLoad::ERROR:
            return "ERROR";
    }
    return "UNKNOWN";
}

void build_nonce(uint8_t src, uint16_t epoch, uint32_t counter, crypto::AeadNonce& nonce_out) {
    nonce_out.fill(0);

    nonce_out[0] = src;

    nonce_out[1] = static_cast<uint8_t>(epoch);
    nonce_out[2] = static_cast<uint8_t>(epoch >> 8);

    nonce_out[3] = static_cast<uint8_t>(counter);
    nonce_out[4] = static_cast<uint8_t>(counter >> 8);
    nonce_out[5] = static_cast<uint8_t>(counter >> 16);
    nonce_out[6] = static_cast<uint8_t>(counter >> 24);

    // Bytes 7..11 stay zero. fill(0) already did that; it is restated here because the
    // padding is part of the frozen layout, not slack.
}

void build_nonce(const NetHeader& header, crypto::AeadNonce& nonce_out) {
    build_nonce(header.src, header.epoch, header.counter, nonce_out);
}

SequencerStatus NonceSequencer::halt(SequencerStatus reason) {
    halted_ = true;
    halt_reason_ = reason;
    return reason;
}

SequencerStatus NonceSequencer::advance_epoch() {
    if (epoch_ >= EPOCH_MAX) {
        // "When epoch itself would wrap, the device must not wrap. It stops and demands a
        // re-key." Wrapping here would reuse (src, epoch, counter) triples that have
        // already encrypted traffic under the same key.
        return halt(SequencerStatus::EPOCH_EXHAUSTED);
    }

    const uint16_t next_epoch = static_cast<uint16_t>(epoch_ + 1);

    // Persist BEFORE the epoch is usable. A crash between the store and the first
    // transmission loses an epoch, which is free; a crash the other way round reuses one.
    if (!store_->store_epoch(next_epoch)) {
        return halt(SequencerStatus::PERSIST_FAILED);
    }

    epoch_ = next_epoch;
    next_counter_ = 0;
    return SequencerStatus::OK;
}

SequencerStatus NonceSequencer::begin_boot(EpochStore& store) {
    store_ = &store;
    started_ = false;
    halted_ = false;
    halt_reason_ = SequencerStatus::OK;
    next_counter_ = 0;

    uint16_t stored = EPOCH_NEVER_TRANSMITTED;
    switch (store.load_epoch(stored)) {
        case EpochLoad::FOUND:
            break;
        case EpochLoad::NOT_FOUND:
            // A device that has never stored an epoch starts from 0, so its first boot
            // transmits under epoch 1.
            stored = EPOCH_NEVER_TRANSMITTED;
            break;
        case EpochLoad::ERROR:
            // Nothing is known about which epochs are spent. Starting from 0 here would
            // reuse every nonce of the first boot under the same key, so this boot sends
            // nothing. Nothing is written either: a value the store could not read is
            // not a value to overwrite.
            return halt(SequencerStatus::LOAD_FAILED);
    }
    epoch_ = stored;

    const SequencerStatus status = advance_epoch();
    if (status != SequencerStatus::OK) {
        return status;
    }

    started_ = true;
    return SequencerStatus::OK;
}

SequencerStatus NonceSequencer::next(uint16_t& epoch_out, uint32_t& counter_out) {
    if (halted_) {
        return halt_reason_;
    }
    if (!started_ || store_ == nullptr) {
        return SequencerStatus::NOT_STARTED;
    }

    if (next_counter_ > counter_ceiling_) {
        const SequencerStatus status = advance_epoch();
        if (status != SequencerStatus::OK) {
            return status;
        }
    }

    epoch_out = epoch_;
    counter_out = next_counter_;
    next_counter_ = next_counter_ + 1;
    return SequencerStatus::OK;
}

SequencerStatus NonceSequencer::next_into(NetHeader& header) {
    uint16_t epoch = 0;
    uint32_t counter = 0;
    const SequencerStatus status = next(epoch, counter);
    if (status != SequencerStatus::OK) {
        return status;
    }

    header.epoch = epoch;
    header.counter = counter;
    return SequencerStatus::OK;
}

}  // namespace wire
}  // namespace obduck
