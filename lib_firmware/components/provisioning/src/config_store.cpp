// Two slots, one switch. See config_store.hpp for the scheme and the one caveat.
//
// Two rules carry all of the safety, and each is enforced in one place:
//
//   1. The active slot is never written. commit() re-scans storage before choosing where to
//      write, so the choice rests on what is actually in flash, not on state this object
//      cached - a caller that skipped recover() still cannot overwrite the live
//      configuration.
//   2. The digest is written last. A slot is valid only when its digest matches its header
//      and payload, so the single write that completes the digest is the commit.

#include "obduck/provisioning/config_store.hpp"

#include "obduck/crypto/crypto.hpp"

#include <cstring>

namespace obduck {
namespace provisioning {
namespace {

constexpr std::size_t HEADER_MAGIC = 0;
constexpr std::size_t HEADER_FORMAT = 4;
constexpr std::size_t HEADER_RESERVED = 6;
constexpr std::size_t HEADER_SEQUENCE = 8;
constexpr std::size_t HEADER_REVISION = 12;
constexpr std::size_t HEADER_LENGTH = 16;

void put_u16(uint8_t* out, uint16_t value) {
    out[0] = static_cast<uint8_t>(value & 0xFFu);
    out[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

void put_u32(uint8_t* out, uint32_t value) {
    for (std::size_t index = 0; index < 4; index = index + 1) {
        out[index] = static_cast<uint8_t>((value >> (8 * index)) & 0xFFu);
    }
}

uint16_t get_u16(const uint8_t* in) {
    return static_cast<uint16_t>(in[0] | (static_cast<uint16_t>(in[1]) << 8));
}

uint32_t get_u32(const uint8_t* in) {
    uint32_t value = 0;
    for (std::size_t index = 0; index < 4; index = index + 1) {
        value = value | (static_cast<uint32_t>(in[index]) << (8 * index));
    }
    return value;
}

}  // namespace

const char* store_error_name(StoreError error) {
    switch (error) {
        case StoreError::OK: return "OK";
        case StoreError::INVALID_ARGUMENT: return "INVALID_ARGUMENT";
        case StoreError::TOO_LARGE: return "TOO_LARGE";
        case StoreError::STORAGE_FAILED: return "STORAGE_FAILED";
    }
    return "UNKNOWN";
}

ConfigStore::ConfigStore(SlotStorage& storage, uint8_t* work, std::size_t work_bytes)
    : storage_(storage), work_(work), work_bytes_(work == nullptr ? 0 : work_bytes) {}

std::size_t ConfigStore::max_payload() const {
    const std::size_t slot_bytes = storage_.slot_bytes();
    const std::size_t slot_limit =
        slot_bytes > SLOT_PAYLOAD_OFFSET ? slot_bytes - SLOT_PAYLOAD_OFFSET : 0;
    // The work buffer holds the header and the payload together, because that is what the
    // digest covers and crypto::sha256 hashes one contiguous run.
    const std::size_t work_limit = work_bytes_ > SLOT_HEADER_BYTES ? work_bytes_ - SLOT_HEADER_BYTES : 0;
    return slot_limit < work_limit ? slot_limit : work_limit;
}

ConfigStore::SlotState ConfigStore::inspect(uint8_t slot) const {
    SlotState state;
    uint8_t header[SLOT_HEADER_BYTES] = {};
    if (!storage_.read(slot, SLOT_DIGEST_BYTES, header, SLOT_HEADER_BYTES)) {
        return state;
    }
    if (get_u32(header + HEADER_MAGIC) != SLOT_MAGIC ||
        get_u16(header + HEADER_FORMAT) != SLOT_FORMAT) {
        return state;
    }
    const uint32_t length = get_u32(header + HEADER_LENGTH);
    // Checked before anything is read on its word: a length is a claim until the digest
    // agrees with it, and it must never size a read past the slot or the work buffer.
    if (length > max_payload()) {
        return state;
    }

    std::memcpy(work_, header, SLOT_HEADER_BYTES);
    if (length != 0 && !storage_.read(slot, SLOT_PAYLOAD_OFFSET, work_ + SLOT_HEADER_BYTES, length)) {
        return state;
    }
    crypto::Sha256Digest computed{};
    crypto::sha256(work_, SLOT_HEADER_BYTES + length, computed);

    uint8_t stored[SLOT_DIGEST_BYTES] = {};
    if (!storage_.read(slot, 0, stored, SLOT_DIGEST_BYTES) ||
        std::memcmp(computed.data(), stored, SLOT_DIGEST_BYTES) != 0) {
        return state;
    }

    state.valid = true;
    state.sequence = get_u32(header + HEADER_SEQUENCE);
    state.revision = get_u32(header + HEADER_REVISION);
    state.length = length;
    return state;
}

void ConfigStore::recover() {
    active_slot_ = SLOT_NONE;
    active_sequence_ = 0;
    active_revision_ = 0;
    active_length_ = 0;

    for (uint8_t slot = 0; slot < SLOT_COUNT; slot = slot + 1) {
        const SlotState state = inspect(slot);
        // Strictly greater: two valid slots with one sequence cannot arise from commit(), and
        // if storage ever shows it anyway the lower slot wins, so the choice is still fixed.
        if (state.valid && (active_slot_ == SLOT_NONE || state.sequence > active_sequence_)) {
            active_slot_ = slot;
            active_sequence_ = state.sequence;
            active_revision_ = state.revision;
            active_length_ = state.length;
        }
    }
}

bool ConfigStore::read_active(uint8_t* out, std::size_t capacity) const {
    if (!has_active() || (out == nullptr && active_length_ != 0) || capacity < active_length_) {
        return false;
    }
    return active_length_ == 0 ||
           storage_.read(active_slot_, SLOT_PAYLOAD_OFFSET, out, active_length_);
}

StoreError ConfigStore::commit(const uint8_t* payload, std::size_t length, uint32_t revision) {
    if (payload == nullptr && length != 0) {
        return StoreError::INVALID_ARGUMENT;
    }
    if (length > max_payload()) {
        return StoreError::TOO_LARGE;
    }

    // Rule 1: decide from what storage actually holds.
    recover();
    const uint8_t target = active_slot_ == 0 ? 1 : 0;
    const uint32_t sequence = has_active() ? active_sequence_ + 1 : 1;

    if (!storage_.erase(target)) {
        return StoreError::STORAGE_FAILED;
    }
    if (length != 0 && !storage_.write(target, SLOT_PAYLOAD_OFFSET, payload, length)) {
        return StoreError::STORAGE_FAILED;
    }

    uint8_t header[SLOT_HEADER_BYTES] = {};
    put_u32(header + HEADER_MAGIC, SLOT_MAGIC);
    put_u16(header + HEADER_FORMAT, SLOT_FORMAT);
    put_u16(header + HEADER_RESERVED, 0);
    put_u32(header + HEADER_SEQUENCE, sequence);
    put_u32(header + HEADER_REVISION, revision);
    put_u32(header + HEADER_LENGTH, static_cast<uint32_t>(length));
    if (!storage_.write(target, SLOT_DIGEST_BYTES, header, SLOT_HEADER_BYTES)) {
        return StoreError::STORAGE_FAILED;
    }

    // Rule 2: the digest, last. Computed from what was asked for, then the slot is read back
    // and verified, so OK means the slot really verifies rather than that the writes returned.
    std::memcpy(work_, header, SLOT_HEADER_BYTES);
    if (length != 0) {
        std::memcpy(work_ + SLOT_HEADER_BYTES, payload, length);
    }
    crypto::Sha256Digest digest{};
    crypto::sha256(work_, SLOT_HEADER_BYTES + length, digest);
    if (!storage_.write(target, 0, digest.data(), SLOT_DIGEST_BYTES)) {
        return StoreError::STORAGE_FAILED;
    }
    const SlotState written = inspect(target);
    if (!written.valid || written.sequence != sequence) {
        return StoreError::STORAGE_FAILED;
    }

    active_slot_ = target;
    active_sequence_ = sequence;
    active_revision_ = revision;
    active_length_ = length;
    return StoreError::OK;
}

}  // namespace provisioning
}  // namespace obduck
