#pragma once

// A fixed-size in-memory object staging slot, for host tests and bring-up: the object
// transfer's counterpart of MemoryStagingStore in dispatcher.hpp. Nothing it holds survives a
// restart, which is exactly what memory is, so it never recovers a transaction. The flash slot
// that does is object_store's FlashObjectStagingStore.

#include "obduck/usb_protocol/object_service.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace usb_protocol {

template <std::size_t CAPACITY>
class MemoryObjectStagingStore : public ObjectStagingStore {
public:
    std::size_t capacity() const override {
        return CAPACITY;
    }

    bool clear() override {
        for (std::size_t index = 0; index < CAPACITY; ++index) {
            bytes_[index] = 0;
        }
        return true;
    }

    bool write(std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (offset > CAPACITY || length > CAPACITY - offset || (data == nullptr && length != 0)) {
            return false;
        }
        for (std::size_t index = 0; index < length; ++index) {
            bytes_[offset + index] = data[index];
        }
        return true;
    }

    bool read(std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (offset > CAPACITY || length > CAPACITY - offset || (out == nullptr && length != 0)) {
            return false;
        }
        for (std::size_t index = 0; index < length; ++index) {
            out[index] = bytes_[offset + index];
        }
        return true;
    }

    // A new transaction starts from an empty slot.
    bool open_transaction(const TransactionId& transaction_id,
                          const ObjectManifest& manifest) override {
        (void)transaction_id;
        (void)manifest;
        return clear();
    }

    bool record_progress(uint32_t next_offset) override {
        return static_cast<std::size_t>(next_offset) <= CAPACITY;
    }

    bool recover_transaction(StagedObjectTransaction& out) const override {
        (void)out;
        return false;
    }

private:
    uint8_t bytes_[CAPACITY] = {};
};

}  // namespace usb_protocol
}  // namespace obduck
