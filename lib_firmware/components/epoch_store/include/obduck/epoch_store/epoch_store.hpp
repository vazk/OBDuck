#pragma once

// The persisted transmit epoch, as a wire::EpochStore over one durable 16-bit cell.
//
// docs/14-wire-format.md and D-045: the epoch is persisted and incremented BEFORE the first
// protected transmission after every boot. wire::NonceSequencer already orders the load, the
// increment and the store; this component makes the store's half of the contract hold:
//
//   - the load is tri-state. A cell that was never written is a fresh device; a cell that
//     could not be read is NOT, and treating it as one would restart at epoch 1 and reuse
//     every nonce of the first boot under the same key. So a failed read is ERROR, and the
//     sequencer transmits nothing that boot.
//   - "durable" is checked, not assumed. After writing, the cell is read back; a write that
//     reports success and reads back anything else is a failure, and the sequencer halts.
//   - the epoch never moves backwards. Storing a value at or below the last one loaded or
//     stored is refused. The sequencer never asks for that; the guard exists so a future
//     caller that did would halt rather than quietly reuse nonces.
//   - nothing is stored before something was loaded, so an unread value is never
//     overwritten blind.
//
// The cell is an interface so all of this runs on the host. The NVS cell is device-only and
// lives in `epoch_store_nvs`.

#include "obduck/wire/nonce.hpp"

#include <cstdint>

namespace obduck {
namespace epoch_store {

enum class CellRead : uint8_t {
    // A value was stored and read back cleanly.
    VALUE = 0,
    // Nothing has ever been stored in this cell.
    ABSENT = 1,
    // The cell could not be read, or held something unusable.
    FAILED = 2
};

const char* cell_read_name(CellRead read);

// One persistent u16. On the device, one NVS key.
class EpochCell {
public:
    EpochCell() = default;
    virtual ~EpochCell() = default;

    EpochCell(const EpochCell& other) = delete;
    EpochCell& operator=(const EpochCell& other) = delete;

    // Writes `value_out` only for VALUE.
    virtual CellRead read(uint16_t& value_out) = 0;

    // Returns true only once the value is committed to storage.
    virtual bool write(uint16_t value) = 0;
};

// Why the last store_epoch() refused, for a log line that says more than "PERSIST_FAILED".
enum class StoreRefusal : uint8_t {
    NONE = 0,
    NOT_LOADED = 1,
    NOT_FORWARD = 2,
    WRITE_FAILED = 3,
    READ_BACK_FAILED = 4,
    READ_BACK_MISMATCH = 5
};

const char* store_refusal_name(StoreRefusal refusal);

class CellEpochStore : public wire::EpochStore {
public:
    explicit CellEpochStore(EpochCell& cell) : cell_(cell) {
    }

    wire::EpochLoad load_epoch(uint16_t& epoch_out) override;
    bool store_epoch(uint16_t epoch) override;

    StoreRefusal last_refusal() const {
        return last_refusal_;
    }

    // How many times the cell was written successfully through this store.
    uint32_t writes() const {
        return writes_;
    }

private:
    EpochCell& cell_;
    bool loaded_ = false;
    bool has_floor_ = false;
    uint16_t floor_ = 0;
    uint32_t writes_ = 0;
    StoreRefusal last_refusal_ = StoreRefusal::NONE;
};

}  // namespace epoch_store
}  // namespace obduck
