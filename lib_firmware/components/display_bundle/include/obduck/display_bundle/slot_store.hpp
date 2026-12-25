#pragma once

// The two display slots, A and B: provisioning's ConfigStore scheme, with one difference that
// matters.
//
// THE SCHEME. A write erases its slot, writes the payload, then the header, then - last - a
// SHA-256 over header and payload. A slot is valid only when that digest matches, so it becomes
// valid in the single final write and never before. A power cut at any point leaves the slot
// either invalid or complete, and leaves the other slot as it was.
//
// THE DIFFERENCE. ConfigStore::commit() picks its own target: the slot that is not the newest.
// A Gauge may be SHOWING the older slot - after the newest was refused at boot and it fell back
// (D-094) - and writing "the slot that is not the newest" would then erase the layout on screen.
// So this store never chooses. Its caller names the slot to write, and the display store names
// the one not in use (display_store.hpp).
//
// Slot layout, little-endian. The same 52-byte header as ConfigStore's, under its own magic, so
// a display partition can never pass for a configuration one or the reverse:
//
//   Off  Size  Field
//   0    32    digest    SHA-256 of bytes [32, 52 + length)   written LAST
//   32   4     magic     "OBDB"
//   36   2     format    DISPLAY_SLOT_FORMAT
//   38   2     reserved  zero
//   40   4     sequence  one more than the highest valid slot's when written; newest wins
//   44   4     object    the bundle's format_version, for GetObjectStatus
//   48   4     length    payload bytes
//   52   -     payload   the display bundle exactly as transferred
//
// Storage is provisioning's SlotStorage, so a device backs it with the disp_a and disp_b
// partitions through provisioning_flash and the host tests back it with simulated flash.

#include "obduck/crypto/crypto.hpp"
#include "obduck/provisioning/config_store.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace display_bundle {

constexpr uint32_t DISPLAY_SLOT_MAGIC = 0x4244424Fu;  // "OBDB" as little-endian bytes
constexpr uint16_t DISPLAY_SLOT_FORMAT = 1;
constexpr std::size_t DISPLAY_SLOT_HEADER_BYTES = provisioning::SLOT_HEADER_BYTES;
constexpr std::size_t DISPLAY_SLOT_PAYLOAD_OFFSET = provisioning::SLOT_PAYLOAD_OFFSET;
constexpr uint8_t DISPLAY_SLOT_COUNT = provisioning::SLOT_COUNT;
constexpr uint8_t DISPLAY_SLOT_NONE = provisioning::SLOT_NONE;

struct SlotInfo {
    // The digest verified. Nothing else here means anything unless this is true.
    bool valid = false;
    uint32_t sequence = 0;
    uint32_t object_format = 0;
    std::size_t length = 0;
    // SHA-256 of the payload alone: the object's identity, which the transfer's manifest names.
    crypto::Sha256Digest object_sha256 = {};
};

class DisplaySlotStore {
public:
    // `work` must hold DISPLAY_SLOT_HEADER_BYTES plus the largest payload.
    DisplaySlotStore(provisioning::SlotStorage& storage, uint8_t* work, std::size_t work_bytes);

    // Reads and verifies one slot from storage. Uses the work buffer.
    SlotInfo inspect(uint8_t slot) const;

    // Copies a slot's payload, re-verifying nothing: call inspect() first. False when `slot`
    // holds more than `capacity`, or storage failed.
    bool read_payload(uint8_t slot, std::size_t length, uint8_t* out, std::size_t capacity) const;

    // Erases `slot` and writes `payload` into it with `sequence`, digest last, then reads it
    // back. The other slot is never touched. OK means the slot verifies, not merely that the
    // writes returned. A failure may still have left the slot valid, if the cut fell after the
    // digest reached storage (config_store.hpp has the same caveat).
    provisioning::StoreError write(uint8_t slot, const uint8_t* payload, std::size_t length,
                                   uint32_t sequence, uint32_t object_format);

    std::size_t max_payload() const;

private:
    provisioning::SlotStorage& storage_;
    uint8_t* work_;
    std::size_t work_bytes_;
};

}  // namespace display_bundle
}  // namespace obduck
