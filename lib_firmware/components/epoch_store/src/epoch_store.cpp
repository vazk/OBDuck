#include "obduck/epoch_store/epoch_store.hpp"

namespace obduck {
namespace epoch_store {

const char* cell_read_name(CellRead read) {
    switch (read) {
        case CellRead::VALUE:
            return "VALUE";
        case CellRead::ABSENT:
            return "ABSENT";
        case CellRead::FAILED:
            return "FAILED";
    }
    return "UNKNOWN";
}

const char* store_refusal_name(StoreRefusal refusal) {
    switch (refusal) {
        case StoreRefusal::NONE:
            return "NONE";
        case StoreRefusal::NOT_LOADED:
            return "NOT_LOADED";
        case StoreRefusal::NOT_FORWARD:
            return "NOT_FORWARD";
        case StoreRefusal::WRITE_FAILED:
            return "WRITE_FAILED";
        case StoreRefusal::READ_BACK_FAILED:
            return "READ_BACK_FAILED";
        case StoreRefusal::READ_BACK_MISMATCH:
            return "READ_BACK_MISMATCH";
    }
    return "UNKNOWN";
}

wire::EpochLoad CellEpochStore::load_epoch(uint16_t& epoch_out) {
    uint16_t value = 0;
    switch (cell_.read(value)) {
        case CellRead::VALUE:
            loaded_ = true;
            has_floor_ = true;
            floor_ = value;
            epoch_out = value;
            return wire::EpochLoad::FOUND;
        case CellRead::ABSENT:
            loaded_ = true;
            has_floor_ = false;
            return wire::EpochLoad::NOT_FOUND;
        case CellRead::FAILED:
            // Not loaded: a store after a failed read would overwrite a value nobody saw.
            loaded_ = false;
            return wire::EpochLoad::ERROR;
    }
    loaded_ = false;
    return wire::EpochLoad::ERROR;
}

bool CellEpochStore::store_epoch(uint16_t epoch) {
    if (!loaded_) {
        last_refusal_ = StoreRefusal::NOT_LOADED;
        return false;
    }
    if (has_floor_ && epoch <= floor_) {
        last_refusal_ = StoreRefusal::NOT_FORWARD;
        return false;
    }

    if (!cell_.write(epoch)) {
        // The value may or may not have reached flash. Either is safe: the sequencer halts
        // for this boot, and the next boot loads whatever is there and moves past it.
        last_refusal_ = StoreRefusal::WRITE_FAILED;
        return false;
    }

    // "Must not return true until the value is durable." A write that said yes is checked
    // by reading it back, because a write that never reached flash and a write that did
    // look the same from the call alone.
    uint16_t read_back = 0;
    const CellRead read = cell_.read(read_back);
    if (read != CellRead::VALUE) {
        last_refusal_ = StoreRefusal::READ_BACK_FAILED;
        return false;
    }
    if (read_back != epoch) {
        last_refusal_ = StoreRefusal::READ_BACK_MISMATCH;
        return false;
    }

    has_floor_ = true;
    floor_ = epoch;
    writes_ = writes_ + 1;
    last_refusal_ = StoreRefusal::NONE;
    return true;
}

}  // namespace epoch_store
}  // namespace obduck
