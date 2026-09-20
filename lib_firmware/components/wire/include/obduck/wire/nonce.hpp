#pragma once

// Nonce construction and the sender's epoch/counter sequence.
//
// Normative: docs/14-wire-format.md section "Nonce construction", frozen by D-045.
//
//     nonce[12] = src (1 B) || epoch (2 B) || counter (4 B) || 0x00 x 5
//
// Uniqueness is the only property that matters, and it holds because (src, epoch, counter)
// never repeats:
//
//   counter  increments on every protected application frame this device sends in this
//            epoch, across RT, CTL and beacon. It never resets within an epoch.
//   epoch    is persisted and incremented BEFORE the first transmission after every boot,
//            and again whenever counter would exceed 0xFFFF0000. Persisting before first
//            transmit is what makes a crash-and-reboot safe.
//   wrap     When epoch itself would wrap the device MUST NOT wrap. It stops and demands a
//            re-key. 65536 epochs is about 65 years at 1000 vehicle starts a year and
//            counter exhaustion at 60 Hz is about 2.3 years, so neither is a practical
//            limit - but the failure is explicit rather than a silent nonce reuse.
//
// The counter is transmitted, not implied: a receiver on a lossy broadcast link cannot
// reconstruct one.

#include "obduck/crypto/crypto.hpp"
#include "obduck/wire/net_header.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace wire {

// The largest counter value an epoch may issue. The specification says the epoch is bumped
// "whenever counter would exceed 0xFFFF0000", so 0xFFFF0000 itself is issuable and
// 0xFFFF0001 is not.
constexpr uint32_t COUNTER_MAX = 0xFFFF0000u;

// A u16 epoch. 0xFFFF is the last usable value; there is no 0x10000.
constexpr uint16_t EPOCH_MAX = 0xFFFFu;

// The epoch a device has never transmitted under. A fresh device persists 0 and the first
// boot increments it to 1 before its first protected frame, so a frame carrying epoch 0 is
// by construction impossible.
constexpr uint16_t EPOCH_NEVER_TRANSMITTED = 0;

// nonce = src || epoch (LE) || counter (LE) || five zero bytes.
void build_nonce(uint8_t src, uint16_t epoch, uint32_t counter, crypto::AeadNonce& nonce_out);

void build_nonce(const NetHeader& header, crypto::AeadNonce& nonce_out);

// The outcome of reading the persisted epoch. Three states, not two, on purpose: a store
// that could only say "no value" would make a read failure look like a fresh device, the
// sequencer would restart at epoch 1, and every nonce of the first boot would be reused
// under the same key. A read that fails must be told apart from a value that was never
// written, and the sequencer refuses to transmit on the former.
enum class EpochLoad : uint8_t {
    // A value was stored and was read back.
    FOUND = 0,
    // No epoch has ever been stored. A fresh device, which starts from 0.
    NOT_FOUND = 1,
    // The store could not be read, or what it held was unusable. Nothing may be sent
    // until it can be.
    ERROR = 2
};

const char* epoch_load_name(EpochLoad load);

// Persistence for the epoch. An interface because the epoch lives in NVS on the target and
// nowhere at all in a host test, and because invariant 9's reasoning applies: the sequencer
// must be testable on a laptop.
//
// store_epoch() must not return true until the value is durable. The whole safety argument
// is that a crash after a successful store can never re-issue a used epoch. load_epoch()
// must report ERROR for anything other than a clean read of a stored value or a clean
// absence of one; an NVS implementation maps a missing key to NOT_FOUND and every other
// failure, including a corrupt value, to ERROR.
class EpochStore {
public:
    EpochStore() = default;
    virtual ~EpochStore() = default;

    EpochStore(const EpochStore& other) = delete;
    EpochStore& operator=(const EpochStore& other) = delete;

    // Writes `epoch_out` only for FOUND.
    virtual EpochLoad load_epoch(uint16_t& epoch_out) = 0;

    // Returns false when the value could not be made durable.
    virtual bool store_epoch(uint16_t epoch) = 0;
};

enum class SequencerStatus : uint8_t {
    OK = 0,
    // next() was called before begin_boot().
    NOT_STARTED = 1,
    // The epoch space is exhausted. The device must stop transmitting and be re-keyed.
    // This is terminal: the sequencer refuses every later call.
    EPOCH_EXHAUSTED = 2,
    // The epoch could not be persisted, so transmitting would risk reusing one after a
    // reboot. Also terminal for this boot.
    PERSIST_FAILED = 3,
    // The persisted epoch could not be read, so nothing is known about which epochs are
    // spent and transmitting would risk reusing one. Terminal for this boot.
    LOAD_FAILED = 4
};

const char* sequencer_status_name(SequencerStatus status);

// Issues (epoch, counter) pairs for this device's protected frames. One instance per
// device, shared across RT, CTL and beacon - the counter is a single cross-plane sequence.
//
// No allocation and no timers; it is pure state plus the store callback.
class NonceSequencer {
public:
    // `counter_ceiling` is the largest counter an epoch may issue and defaults to the frozen
    // COUNTER_MAX. It is a parameter for one reason: driving the counter-exhaustion path
    // through 4.29 billion nonces is not a unit test anybody runs, and a rule with no
    // executable proof is a rule nobody has checked. Product code uses the default, and
    // wire_nonce_test asserts that the default is the frozen value.
    explicit NonceSequencer(uint32_t counter_ceiling = COUNTER_MAX)
        : counter_ceiling_(counter_ceiling) {
    }

    uint32_t counter_ceiling() const {
        return counter_ceiling_;
    }

    // Loads the persisted epoch, increments it, and persists the new value BEFORE any
    // transmission is permitted. Refuses when the previous epoch was already EPOCH_MAX,
    // and halts without writing anything when the store could not be read.
    SequencerStatus begin_boot(EpochStore& store);

    // Issues the next (epoch, counter). Rolls to a new persisted epoch when the counter is
    // exhausted, and halts rather than wrapping the epoch.
    SequencerStatus next(uint16_t& epoch_out, uint32_t& counter_out);

    // Convenience: fills the sequenced fields of a header that already has dst/src/plane.
    SequencerStatus next_into(NetHeader& header);

    bool is_started() const {
        return started_;
    }

    // True once the sequencer has refused permanently. A halted sequencer never issues
    // another nonce, which is the fail-closed half of "must not wrap".
    bool is_halted() const {
        return halted_;
    }

    SequencerStatus halt_reason() const {
        return halt_reason_;
    }

    uint16_t epoch() const {
        return epoch_;
    }

    // The counter the next call to next() will issue.
    uint32_t next_counter() const {
        return next_counter_;
    }

private:
    SequencerStatus advance_epoch();
    SequencerStatus halt(SequencerStatus reason);

    uint32_t counter_ceiling_ = COUNTER_MAX;
    EpochStore* store_ = nullptr;
    bool started_ = false;
    bool halted_ = false;
    SequencerStatus halt_reason_ = SequencerStatus::OK;
    uint16_t epoch_ = EPOCH_NEVER_TRANSMITTED;
    uint32_t next_counter_ = 0;
};

}  // namespace wire
}  // namespace obduck
