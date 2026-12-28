#pragma once

// The object transfer's inactive staging slot, in flash (D-094; docs/17 § Object transfer and
// layout install, § Interruptions): the half of an object transaction that must survive a
// power cut before commit. After a reboot GetObjectTransferStatus must still name the
// transaction, its manifest's SHA-256 and its next offset, so the Console resumes instead of
// starting over. One slot per device, separate from provisioning's, with no expiry.
//
// THE SCHEME is provisioning's FlashStagingStore (provisioning/staging_store.hpp), over the
// same StagingFlash interface, with a record that holds the manifest in its protobuf encoding.
// Sectors 0 and 1 are metadata; everything after them is the object's bytes, at the offsets the
// transaction names. Two sectors, because the progress bitmap counts one bit per byte: a
// display bundle of format 2's 31,302 bytes needs 3,913 bytes of bitmap, more than one sector
// holds beside the record (D-100).
//
//   Sectors 0 and 1, one run:
//     Off  Size  Field
//     0    32    digest            SHA-256 of [32, OBJECT_STAGING_RECORD_BYTES) - written LAST
//     32   4     magic             "OBOS"
//     36   2     format            OBJECT_STAGING_FORMAT
//     38   2     reserved          zero
//     40   16    transaction_id
//     56   2     manifest_length   at most MAX_OBJECT_MANIFEST_ENCODED
//     58   150   manifest          obduck.ctl.ObjectManifest, encoded; zero after its length
//     256  ...   progress          one bit per staged byte, cleared from 1 to 0 as bytes land;
//                                  it runs on into sector 1
//
// A record is believed only when its digest matches and its manifest decodes, so a cut while
// writing it leaves either nothing or the whole record. Progress is a thermometer: data is
// written before the bits that claim it, and only 1 -> 0 transitions are made, so a cut during
// either leaves a true prefix, and the next offset is the longest run of cleared bits from bit
// zero. A cut during a data write leaves torn bytes past the recorded offset; the Console's
// resume sends the same bytes, and NOR-programming them over the torn attempt finishes it.
// Bytes that differ are refused by the whole-object SHA-256 at commit, never activated.
//
// The encoded manifest, rather than a fixed field layout, is what lets V1's other object types
// reuse the record unchanged. An object holds no secret, but clear() and the scrub at boot
// still erase the data sectors: abort means gone, and stale bytes are never mistaken for a
// transfer.
//
// Geometry and the size bound are the caller's: the Gauge's disp_stage partition, sized for
// MAX_DISPLAY_BUNDLE_BYTES.

#include "obduck/provisioning/staging_store.hpp"
#include "obduck/usb_protocol/object_service.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace object_store {

constexpr std::size_t OBJECT_STAGING_METADATA_SECTORS = 2;
constexpr std::size_t OBJECT_STAGING_RECORD_BYTES = 208;
constexpr std::size_t OBJECT_STAGING_PROGRESS_OFFSET = 256;
constexpr uint32_t OBJECT_STAGING_MAGIC = 0x534F424Fu;  // "OBOS" as little-endian bytes
// 2: two metadata sectors. A format 1 record, from a build with one, is scrubbed at boot.
constexpr uint16_t OBJECT_STAGING_FORMAT = 2;

class FlashObjectStagingStore : public usb_protocol::ObjectStagingStore {
public:
    // `max_object_bytes` is the largest object this device accepts; capacity() never exceeds
    // it, the data sectors that exist, or what the progress bitmap can count.
    FlashObjectStagingStore(provisioning::StagingFlash& flash, std::size_t max_object_bytes);

    // Call once at boot, before the dispatcher is built. Keeps a valid pending transaction
    // and scrubs whatever a cut left behind that is not one.
    void boot();

    std::size_t capacity() const override {
        return capacity_;
    }

    bool clear() override;
    bool write(std::size_t offset, const uint8_t* data, std::size_t length) override;
    bool read(std::size_t offset, uint8_t* out, std::size_t length) const override;
    bool open_transaction(const usb_protocol::TransactionId& transaction_id,
                          const usb_protocol::ObjectManifest& manifest) override;
    bool record_progress(uint32_t next_offset) override;
    bool recover_transaction(usb_protocol::StagedObjectTransaction& out) const override;

private:
    bool erase_metadata();
    bool erase_data();
    bool sector_is_erased(std::size_t sector) const;
    uint32_t progress_recorded(uint32_t limit) const;

    provisioning::StagingFlash& flash_;
    std::size_t capacity_ = 0;
    std::size_t data_sectors_ = 0;
    // Bytes already claimed by progress bits. Saves reading the bitmap per chunk.
    uint32_t progress_ = 0;
};

}  // namespace object_store
}  // namespace obduck
