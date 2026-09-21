#pragma once

// The active configuration: two slots, one switch, and nothing in between.
//
// docs/17-mvp-usb-protocol.md: "Power loss or cable removal before successful commit leaves the
// previous configuration active." Invariant 14 says the same of every staged object. This is
// where that becomes true of storage rather than of a comment.
//
// THE SCHEME. Two slots. The active one is never written. A commit erases the other, writes
// the payload, then the header, then - last - a SHA-256 over header and payload. A slot is
// valid only when that digest matches, so it becomes valid in the single final write and not
// before. Recovery picks the valid slot with the higher sequence number.
//
// So a power cut at any point during a commit leaves one of exactly two outcomes after the
// next boot: the previous configuration, complete, or the new one, complete. Never a mixture,
// and never nothing when there was something before. The tests cut power at every byte and
// every erase of a commit and check precisely that.
//
// The one case a caller must know about: a commit that reports failure may still have become
// active, if the cut fell after the digest reached storage but before the write returned.
// docs/17 already handles it - "Reconnecting Hello proves which revision became active" - so
// a Console never trusts a commit's reply over the device's own report.
//
// Slot layout, little-endian:
//
//   Off  Size  Field
//   0    32    digest    SHA-256 of bytes [32, 52 + length)   written LAST
//   32   4     magic     "OBCF"
//   36   2     format    SLOT_FORMAT
//   38   2     reserved  zero
//   40   4     sequence  one more than the slot it replaced; decides which slot is active
//   44   4     revision  the project revision inside the payload, for rollback checks
//   48   4     length    payload bytes
//   52   -     payload   the provisioning bundle exactly as committed
//
// Storage is the caller's, and so is the work buffer recovery hashes through, because the
// payload is several kilobytes and a device keeps that in static memory, not on a stack.

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace provisioning {

constexpr std::size_t SLOT_DIGEST_BYTES = 32;
constexpr std::size_t SLOT_HEADER_BYTES = 20;
constexpr std::size_t SLOT_PAYLOAD_OFFSET = SLOT_DIGEST_BYTES + SLOT_HEADER_BYTES;
constexpr uint32_t SLOT_MAGIC = 0x4643424Fu;  // "OBCF" as little-endian bytes
constexpr uint16_t SLOT_FORMAT = 1;
constexpr uint8_t SLOT_COUNT = 2;
constexpr uint8_t SLOT_NONE = 0xFFu;

// Raw persistent storage for the two slots. A device backs it with two flash partitions; the
// host backs it with memory that can be told to lose power partway through a write.
//
// erase() sets a whole slot to 0xFF, as NOR flash does. write() may only be called on erased
// bytes. Either returns false when the storage failed, and a failure may leave the operation
// partly done: that is the case this whole component exists to survive.
class SlotStorage {
public:
    virtual ~SlotStorage() = default;
    virtual std::size_t slot_bytes() const = 0;
    virtual bool erase(uint8_t slot) = 0;
    virtual bool write(uint8_t slot, std::size_t offset, const uint8_t* data,
                       std::size_t length) = 0;
    virtual bool read(uint8_t slot, std::size_t offset, uint8_t* out,
                      std::size_t length) const = 0;
};

enum class StoreError : uint8_t {
    OK = 0,
    // A null payload with a non-zero length. A caller defect, never a storage state.
    INVALID_ARGUMENT,
    // The payload does not fit a slot, or the work buffer cannot hold it.
    TOO_LARGE,
    // The storage reported a failure. The previous configuration is still the active one in
    // this boot; see the header comment for what the next boot may find.
    STORAGE_FAILED
};

const char* store_error_name(StoreError error);

class ConfigStore {
public:
    // `work` must hold SLOT_HEADER_BYTES plus the largest payload that will be committed.
    ConfigStore(SlotStorage& storage, uint8_t* work, std::size_t work_bytes);

    // Scans both slots and makes the valid one with the higher sequence active. Call once at
    // boot, before anything reads the configuration.
    void recover();

    bool has_active() const {
        return active_slot_ != SLOT_NONE;
    }
    uint8_t active_slot() const {
        return active_slot_;
    }
    uint32_t active_sequence() const {
        return active_sequence_;
    }
    uint32_t active_revision() const {
        return active_revision_;
    }
    std::size_t active_length() const {
        return active_length_;
    }

    // Copies the active payload. False when nothing is active or `capacity` is too small.
    bool read_active(uint8_t* out, std::size_t capacity) const;

    // Writes `payload` to the inactive slot and makes it active. Nothing about the active slot
    // changes until this returns OK.
    StoreError commit(const uint8_t* payload, std::size_t length, uint32_t revision);

private:
    struct SlotState {
        bool valid = false;
        uint32_t sequence = 0;
        uint32_t revision = 0;
        std::size_t length = 0;
    };

    SlotState inspect(uint8_t slot) const;
    std::size_t max_payload() const;

    SlotStorage& storage_;
    uint8_t* work_;
    std::size_t work_bytes_;

    uint8_t active_slot_ = SLOT_NONE;
    uint32_t active_sequence_ = 0;
    uint32_t active_revision_ = 0;
    std::size_t active_length_ = 0;
};

}  // namespace provisioning
}  // namespace obduck
