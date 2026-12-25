// Digest-last slots, with the target named by the caller. See slot_store.hpp.

#include "obduck/display_bundle/slot_store.hpp"

#include <cstring>

namespace obduck {
namespace display_bundle {
namespace {

using provisioning::StoreError;

constexpr std::size_t DIGEST_BYTES = provisioning::SLOT_DIGEST_BYTES;
constexpr std::size_t HEADER_MAGIC = 0;
constexpr std::size_t HEADER_FORMAT = 4;
constexpr std::size_t HEADER_RESERVED = 6;
constexpr std::size_t HEADER_SEQUENCE = 8;
constexpr std::size_t HEADER_OBJECT = 12;
constexpr std::size_t HEADER_LENGTH = 16;

static_assert(DISPLAY_SLOT_HEADER_BYTES == 20, "the header is ConfigStore's 20 bytes");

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

DisplaySlotStore::DisplaySlotStore(provisioning::SlotStorage& storage, uint8_t* work,
                                   std::size_t work_bytes)
    : storage_(storage), work_(work), work_bytes_(work == nullptr ? 0 : work_bytes) {}

std::size_t DisplaySlotStore::max_payload() const {
    const std::size_t slot_bytes = storage_.slot_bytes();
    const std::size_t slot_limit =
        slot_bytes > DISPLAY_SLOT_PAYLOAD_OFFSET ? slot_bytes - DISPLAY_SLOT_PAYLOAD_OFFSET : 0;
    // The digest covers header and payload as one run, because crypto::sha256 is one-shot.
    const std::size_t work_limit =
        work_bytes_ > DISPLAY_SLOT_HEADER_BYTES ? work_bytes_ - DISPLAY_SLOT_HEADER_BYTES : 0;
    return slot_limit < work_limit ? slot_limit : work_limit;
}

SlotInfo DisplaySlotStore::inspect(uint8_t slot) const {
    SlotInfo info;
    if (slot >= DISPLAY_SLOT_COUNT) {
        return info;
    }
    uint8_t header[DISPLAY_SLOT_HEADER_BYTES] = {};
    if (!storage_.read(slot, DIGEST_BYTES, header, DISPLAY_SLOT_HEADER_BYTES)) {
        return info;
    }
    if (get_u32(header + HEADER_MAGIC) != DISPLAY_SLOT_MAGIC ||
        get_u16(header + HEADER_FORMAT) != DISPLAY_SLOT_FORMAT) {
        return info;
    }
    // A length is a claim until the digest agrees, and it must never size a read past the slot
    // or the work buffer.
    const uint32_t length = get_u32(header + HEADER_LENGTH);
    if (length > max_payload()) {
        return info;
    }
    std::memcpy(work_, header, DISPLAY_SLOT_HEADER_BYTES);
    if (length != 0 && !storage_.read(slot, DISPLAY_SLOT_PAYLOAD_OFFSET,
                                      work_ + DISPLAY_SLOT_HEADER_BYTES, length)) {
        return info;
    }
    crypto::Sha256Digest computed{};
    crypto::sha256(work_, DISPLAY_SLOT_HEADER_BYTES + length, computed);
    uint8_t stored[DIGEST_BYTES] = {};
    if (!storage_.read(slot, 0, stored, DIGEST_BYTES) ||
        std::memcmp(computed.data(), stored, DIGEST_BYTES) != 0) {
        return info;
    }

    info.valid = true;
    info.sequence = get_u32(header + HEADER_SEQUENCE);
    info.object_format = get_u32(header + HEADER_OBJECT);
    info.length = length;
    crypto::sha256(work_ + DISPLAY_SLOT_HEADER_BYTES, length, info.object_sha256);
    return info;
}

bool DisplaySlotStore::read_payload(uint8_t slot, std::size_t length, uint8_t* out,
                                    std::size_t capacity) const {
    if (slot >= DISPLAY_SLOT_COUNT || length > capacity || (out == nullptr && length != 0)) {
        return false;
    }
    return length == 0 || storage_.read(slot, DISPLAY_SLOT_PAYLOAD_OFFSET, out, length);
}

StoreError DisplaySlotStore::write(uint8_t slot, const uint8_t* payload, std::size_t length,
                                   uint32_t sequence, uint32_t object_format) {
    if (slot >= DISPLAY_SLOT_COUNT || (payload == nullptr && length != 0)) {
        return StoreError::INVALID_ARGUMENT;
    }
    if (length > max_payload()) {
        return StoreError::TOO_LARGE;
    }
    if (!storage_.erase(slot)) {
        return StoreError::STORAGE_FAILED;
    }
    if (length != 0 && !storage_.write(slot, DISPLAY_SLOT_PAYLOAD_OFFSET, payload, length)) {
        return StoreError::STORAGE_FAILED;
    }

    uint8_t header[DISPLAY_SLOT_HEADER_BYTES] = {};
    put_u32(header + HEADER_MAGIC, DISPLAY_SLOT_MAGIC);
    put_u16(header + HEADER_FORMAT, DISPLAY_SLOT_FORMAT);
    put_u16(header + HEADER_RESERVED, 0);
    put_u32(header + HEADER_SEQUENCE, sequence);
    put_u32(header + HEADER_OBJECT, object_format);
    put_u32(header + HEADER_LENGTH, static_cast<uint32_t>(length));
    if (!storage_.write(slot, DIGEST_BYTES, header, DISPLAY_SLOT_HEADER_BYTES)) {
        return StoreError::STORAGE_FAILED;
    }

    // The digest, last. memmove: a caller may hand in a payload that already sits in the work
    // buffer after the header.
    std::memcpy(work_, header, DISPLAY_SLOT_HEADER_BYTES);
    if (length != 0) {
        std::memmove(work_ + DISPLAY_SLOT_HEADER_BYTES, payload, length);
    }
    crypto::Sha256Digest digest{};
    crypto::sha256(work_, DISPLAY_SLOT_HEADER_BYTES + length, digest);
    if (!storage_.write(slot, 0, digest.data(), DIGEST_BYTES)) {
        return StoreError::STORAGE_FAILED;
    }
    const SlotInfo written = inspect(slot);
    if (!written.valid || written.sequence != sequence || written.length != length) {
        return StoreError::STORAGE_FAILED;
    }
    return StoreError::OK;
}

}  // namespace display_bundle
}  // namespace obduck
