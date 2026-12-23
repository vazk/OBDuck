#pragma once

// The inactive staging slot, in flash: the half of a provisioning transaction that must
// survive a power cut before commit (docs/17 transaction steps 3 and 4, invariant 14).
//
// docs/17: "MVP has one bounded staging slot and no clock-based expiry: it persists until
// commit, AbortProvision, or an explicitly confirmed BeginProvision that replaces a different
// pending transaction." After a reboot GetProvisionStatus must still name the transaction
// and its next offset, so a Console can resume instead of starting over.
//
// THE SCHEME. Sector 0 is metadata; everything after it is the bundle's bytes, written at the
// offsets the transaction names.
//
//   Sector 0:
//     Off  Size  Field
//     0    32    digest     SHA-256 of [32, RECORD_BYTES) - written LAST
//     32   4     magic      "OBST"
//     36   2     format     STAGING_FORMAT
//     38   2     reserved   zero
//     40   16    transaction_id
//     56   4     bundle_format_version
//     60   4     project_revision
//     64   8     encoded_size
//     72   8     decoded_size_limit
//     80   32    sha256 of the bundle
//     112  1+16  target_device_id  (length, bytes)
//     129  1+16  project_id
//     146  1+32  target_hardware
//     256  ...   progress   one bit per staged byte, cleared from 1 to 0 as bytes land
//
// A record is valid only when its digest matches, so a power cut anywhere in writing it
// leaves either nothing or the complete record, and no partly written one is ever believed.
//
// Progress is a thermometer: bit N cleared means staged byte N is durable. Data is written
// before the bits that claim it, and only 1 -> 0 transitions are ever made, which is what NOR
// flash can do without an erase; a progress update needs no log, no compaction and no
// checksum. A cut during that update leaves some prefix of the cleared bits, which is still
// true, because the data those bits claim was written first. The next offset is the length
// of the longest run of cleared bits from bit zero.
//
// A cut during a data write leaves the torn chunk's bytes partly programmed beyond the
// recorded offset. When the Console resumes it sends those same bytes again - the same
// transaction with the same manifest hash - and NOR-programming identical bytes over a torn
// attempt only finishes it. Bytes that differ are a Console defect that the whole-object
// SHA-256 refuses at commit, never a corruption of the active configuration.
//
// Erasing covers the secrets too. A staged bundle holds keys in the clear, so clear() and the
// scrub at boot erase the data sectors as well as the record: abort means gone, not hidden.
//
// Storage geometry and the size bound are the caller's. Sized for the bundle limit from
// schema/provisioning.options; see fw_hub's partition table.

#include "obduck/usb_protocol/dispatcher.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace provisioning {

constexpr std::size_t STAGING_METADATA_SECTORS = 1;
constexpr std::size_t STAGING_RECORD_BYTES = 180;
constexpr std::size_t STAGING_PROGRESS_OFFSET = 256;
constexpr uint32_t STAGING_MAGIC = 0x5453424Fu;  // "OBST" as little-endian bytes
constexpr uint16_t STAGING_FORMAT = 1;

// Raw NOR flash for the staging partition. A device backs it with esp_partition; the host
// backs it with memory that can lose power partway through a write.
//
// erase_sector() returns every byte of one sector to 0xFF. program() may only clear bits:
// programming a byte over an unerased one yields the AND of the two.
class StagingFlash {
public:
    virtual ~StagingFlash() = default;
    virtual std::size_t total_bytes() const = 0;
    virtual std::size_t sector_bytes() const = 0;
    virtual bool erase_sector(std::size_t sector) = 0;
    virtual bool program(std::size_t offset, const uint8_t* data, std::size_t length) = 0;
    virtual bool read(std::size_t offset, uint8_t* out, std::size_t length) const = 0;
};

class FlashStagingStore : public usb_protocol::StagingStore {
public:
    // `max_bundle_bytes` is the largest bundle this device accepts; capacity() never exceeds
    // it or the data sectors that exist.
    FlashStagingStore(StagingFlash& flash, std::size_t max_bundle_bytes);

    // Call once at boot, before the dispatcher is built. Keeps a valid pending transaction
    // and scrubs what a cut left behind that is not one.
    void boot();

    std::size_t capacity() const override {
        return capacity_;
    }

    bool clear() override;
    bool write(std::size_t offset, const uint8_t* data, std::size_t length) override;
    bool read(std::size_t offset, uint8_t* out, std::size_t length) const override;
    bool open_transaction(const usb_protocol::TransactionId& transaction_id,
                          const usb_protocol::BundleManifest& manifest) override;
    bool record_progress(uint32_t next_offset) override;
    bool recover_transaction(usb_protocol::StagedTransaction& out) const override;

private:
    bool erase_metadata();
    bool erase_data();
    bool sector_is_erased(std::size_t sector) const;
    uint32_t progress_recorded(uint32_t limit) const;

    StagingFlash& flash_;
    std::size_t capacity_ = 0;
    std::size_t data_sectors_ = 0;
    // Bytes of data already claimed by progress bits. Saves reading the bitmap per chunk.
    uint32_t progress_ = 0;
};

}  // namespace provisioning
}  // namespace obduck
