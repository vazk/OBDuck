// The object staging slot in flash. The header explains the scheme and why it is power-safe.
//
// The three orderings of provisioning's staging store, each enforced in exactly one place:
//
//   1. Erase before write, record last. open_transaction() erases everything, then writes the
//      record, and writes its digest last; a record is believed only when its digest matches.
//   2. Data before the bits that claim it. record_progress() runs only after the chunk's
//      bytes reached flash, so every claimed byte is really there.
//   3. Invalidate before erasing. clear() erases the metadata sector first, which ends the
//      transaction at once, and only then the data sectors, so a cut in between never leaves
//      bytes with a record still pointing at them.

#include "obduck/object_store/flash_object_staging_store.hpp"

#include "obduck/crypto/crypto.hpp"
#include "obduck/usb_protocol/object_messages.hpp"

#include <cstring>

namespace obduck {
namespace object_store {
namespace {

using usb_protocol::MAX_OBJECT_MANIFEST_ENCODED;
using usb_protocol::ObjectManifest;
using usb_protocol::StagedObjectTransaction;
using usb_protocol::TransactionId;

constexpr std::size_t RECORD_DIGEST_OFFSET = 0;
constexpr std::size_t RECORD_DIGEST_BYTES = 32;
constexpr std::size_t RECORD_BODY_OFFSET = 32;
constexpr std::size_t FIELD_MAGIC = 32;
constexpr std::size_t FIELD_FORMAT = 36;
constexpr std::size_t FIELD_TRANSACTION_ID = 40;
constexpr std::size_t FIELD_MANIFEST_LENGTH = 56;
constexpr std::size_t FIELD_MANIFEST = 58;

constexpr std::size_t ID_BYTES = 16;

static_assert(FIELD_MANIFEST + MAX_OBJECT_MANIFEST_ENCODED <= OBJECT_STAGING_RECORD_BYTES,
              "the encoded manifest must fit the record");
static_assert(OBJECT_STAGING_RECORD_BYTES <= OBJECT_STAGING_PROGRESS_OFFSET,
              "the record must end before the progress bitmap");

constexpr uint8_t ERASED = 0xFFu;
constexpr std::size_t PROGRESS_BLOCK_BYTES = 64;
constexpr std::size_t VERIFY_BLOCK_BYTES = 128;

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

void digest_record_body(const uint8_t* record, crypto::Sha256Digest& out) {
    crypto::sha256(record + RECORD_BODY_OFFSET, OBJECT_STAGING_RECORD_BYTES - RECORD_BODY_OFFSET,
                   out);
}

// The thermometer value of the bitmap byte at `byte_index` when bits [0, bit_count) are
// cleared, LSB first within each byte.
uint8_t progress_byte_value(uint32_t byte_index, uint32_t bit_count) {
    const uint32_t byte_start = byte_index * 8;
    if (bit_count >= byte_start + 8) {
        return 0x00u;
    }
    if (bit_count <= byte_start) {
        return ERASED;
    }
    return static_cast<uint8_t>(0xFFu << (bit_count - byte_start));
}

}  // namespace

FlashObjectStagingStore::FlashObjectStagingStore(provisioning::StagingFlash& flash,
                                                 std::size_t max_object_bytes)
    : flash_(flash) {
    const std::size_t sector = flash_.sector_bytes();
    if (sector == 0 || sector <= OBJECT_STAGING_PROGRESS_OFFSET) {
        return;
    }
    const std::size_t total_sectors = flash_.total_bytes() / sector;
    if (total_sectors <= OBJECT_STAGING_METADATA_SECTORS) {
        return;
    }
    data_sectors_ = total_sectors - OBJECT_STAGING_METADATA_SECTORS;
    const std::size_t data_bytes = data_sectors_ * sector;
    // One progress bit per staged byte has to fit beside the record in the metadata sectors.
    const std::size_t bitmap_limit =
        (OBJECT_STAGING_METADATA_SECTORS * sector - OBJECT_STAGING_PROGRESS_OFFSET) * 8;

    capacity_ = data_bytes;
    if (bitmap_limit < capacity_) {
        capacity_ = bitmap_limit;
    }
    if (max_object_bytes < capacity_) {
        capacity_ = max_object_bytes;
    }
}

bool FlashObjectStagingStore::sector_is_erased(std::size_t sector) const {
    const std::size_t sector_size = flash_.sector_bytes();
    uint8_t block[VERIFY_BLOCK_BYTES];
    for (std::size_t offset = 0; offset < sector_size; offset = offset + VERIFY_BLOCK_BYTES) {
        const std::size_t length = sector_size - offset < VERIFY_BLOCK_BYTES ? sector_size - offset
                                                                             : VERIFY_BLOCK_BYTES;
        if (!flash_.read(sector * sector_size + offset, block, length)) {
            return false;
        }
        for (std::size_t index = 0; index < length; index = index + 1) {
            if (block[index] != ERASED) {
                return false;
            }
        }
    }
    return true;
}

bool FlashObjectStagingStore::erase_metadata() {
    // The record's sector first: once it is erased no transaction can be read, whatever a cut
    // leaves of the progress bits after it.
    for (std::size_t sector = 0; sector < OBJECT_STAGING_METADATA_SECTORS; sector = sector + 1) {
        if (!sector_is_erased(sector) && !flash_.erase_sector(sector)) {
            return false;
        }
    }
    return true;
}

bool FlashObjectStagingStore::erase_data() {
    for (std::size_t sector = 0; sector < data_sectors_; sector = sector + 1) {
        const std::size_t sector_number = OBJECT_STAGING_METADATA_SECTORS + sector;
        if (!sector_is_erased(sector_number) && !flash_.erase_sector(sector_number)) {
            return false;
        }
    }
    return true;
}

void FlashObjectStagingStore::boot() {
    StagedObjectTransaction recovered;
    if (recover_transaction(recovered)) {
        // Saves the next record_progress() from re-programming bits that are already clear.
        progress_ = recovered.next_offset;
        return;
    }
    // Nothing valid is pending, so anything still in flash is debris a cut left: a half-written
    // record, a stale digest, or a cleared transfer's bytes.
    erase_metadata();
    erase_data();
    progress_ = 0;
}

bool FlashObjectStagingStore::clear() {
    if (capacity_ == 0) {
        return false;
    }
    // Rule 3: the record first.
    if (!erase_metadata() || !erase_data()) {
        return false;
    }
    progress_ = 0;
    return true;
}

bool FlashObjectStagingStore::write(std::size_t offset, const uint8_t* data, std::size_t length) {
    if (capacity_ == 0 || offset > capacity_ || length > capacity_ - offset ||
        (data == nullptr && length != 0)) {
        return false;
    }
    if (length == 0) {
        return true;
    }
    const std::size_t base = OBJECT_STAGING_METADATA_SECTORS * flash_.sector_bytes();
    return flash_.program(base + offset, data, length);
}

bool FlashObjectStagingStore::read(std::size_t offset, uint8_t* out, std::size_t length) const {
    if (capacity_ == 0 || offset > capacity_ || length > capacity_ - offset ||
        (out == nullptr && length != 0)) {
        return false;
    }
    if (length == 0) {
        return true;
    }
    const std::size_t base = OBJECT_STAGING_METADATA_SECTORS * flash_.sector_bytes();
    return flash_.read(base + offset, out, length);
}

bool FlashObjectStagingStore::open_transaction(const TransactionId& transaction_id,
                                               const ObjectManifest& manifest) {
    if (capacity_ == 0 || transaction_id.length() != ID_BYTES ||
        manifest.encoded_size > capacity_) {
        return false;
    }
    uint8_t record[OBJECT_STAGING_RECORD_BYTES];
    std::memset(record, 0x00, sizeof(record));
    std::size_t manifest_length = 0;
    if (!usb_protocol::encode_object_manifest(manifest, record + FIELD_MANIFEST,
                                              MAX_OBJECT_MANIFEST_ENCODED, manifest_length)) {
        return false;
    }
    // Rule 1. Everything erased first: the previous record cannot be read any more, and these
    // bytes can be programmed without an erase of their own.
    if (!clear()) {
        return false;
    }

    put_u32(record + FIELD_MAGIC, OBJECT_STAGING_MAGIC);
    put_u16(record + FIELD_FORMAT, OBJECT_STAGING_FORMAT);
    std::memcpy(record + FIELD_TRANSACTION_ID, transaction_id.data(), ID_BYTES);
    put_u16(record + FIELD_MANIFEST_LENGTH, static_cast<uint16_t>(manifest_length));

    crypto::Sha256Digest digest{};
    digest_record_body(record, digest);

    if (!flash_.program(RECORD_BODY_OFFSET, record + RECORD_BODY_OFFSET,
                        OBJECT_STAGING_RECORD_BYTES - RECORD_BODY_OFFSET)) {
        return false;
    }
    if (!flash_.program(RECORD_DIGEST_OFFSET, digest.data(), RECORD_DIGEST_BYTES)) {
        return false;
    }
    progress_ = 0;
    return true;
}

bool FlashObjectStagingStore::record_progress(uint32_t next_offset) {
    if (capacity_ == 0 || next_offset > capacity_) {
        return false;
    }
    if (next_offset <= progress_) {
        return true;  // nothing to claim that is not already claimed
    }

    uint32_t byte_index = progress_ / 8;
    const uint32_t end_byte = (next_offset - 1) / 8;
    while (byte_index <= end_byte) {
        uint8_t block[PROGRESS_BLOCK_BYTES];
        uint32_t filled = 0;
        while (filled < PROGRESS_BLOCK_BYTES && byte_index + filled <= end_byte) {
            block[filled] = progress_byte_value(byte_index + filled, next_offset);
            filled = filled + 1;
        }
        // Lower bytes first: a cut partway through leaves a shorter, still-true prefix.
        if (!flash_.program(OBJECT_STAGING_PROGRESS_OFFSET + byte_index, block, filled)) {
            return false;
        }
        byte_index = byte_index + filled;
    }
    progress_ = next_offset;
    return true;
}

uint32_t FlashObjectStagingStore::progress_recorded(uint32_t limit) const {
    uint32_t bits = 0;
    uint8_t block[PROGRESS_BLOCK_BYTES];
    uint32_t byte_index = 0;
    while (bits < limit) {
        const uint32_t remaining_bytes = (limit - bits + 7) / 8;
        const std::size_t length =
            remaining_bytes < PROGRESS_BLOCK_BYTES ? remaining_bytes : PROGRESS_BLOCK_BYTES;
        if (!flash_.read(OBJECT_STAGING_PROGRESS_OFFSET + byte_index, block, length)) {
            return bits;
        }
        for (std::size_t index = 0; index < length; index = index + 1) {
            const uint8_t value = block[index];
            if (value == 0x00u) {
                bits = bits + 8;
                continue;
            }
            // The first set bit ends the run of cleared ones; a torn program beyond a hole is
            // not progress.
            uint32_t run = 0;
            while (run < 8 && ((value >> run) & 1u) == 0) {
                run = run + 1;
            }
            bits = bits + run;
            return bits < limit ? bits : limit;
        }
        byte_index = byte_index + static_cast<uint32_t>(length);
    }
    return bits < limit ? bits : limit;
}

bool FlashObjectStagingStore::recover_transaction(StagedObjectTransaction& out) const {
    if (capacity_ == 0) {
        return false;
    }
    uint8_t record[OBJECT_STAGING_RECORD_BYTES];
    if (!flash_.read(0, record, sizeof(record))) {
        return false;
    }
    if (get_u32(record + FIELD_MAGIC) != OBJECT_STAGING_MAGIC ||
        get_u16(record + FIELD_FORMAT) != OBJECT_STAGING_FORMAT) {
        return false;
    }
    crypto::Sha256Digest digest{};
    digest_record_body(record, digest);
    if (std::memcmp(digest.data(), record + RECORD_DIGEST_OFFSET, RECORD_DIGEST_BYTES) != 0) {
        return false;
    }

    const std::size_t manifest_length = get_u16(record + FIELD_MANIFEST_LENGTH);
    if (manifest_length > MAX_OBJECT_MANIFEST_ENCODED) {
        return false;
    }
    StagedObjectTransaction recovered;
    if (!usb_protocol::decode_object_manifest(record + FIELD_MANIFEST, manifest_length,
                                              recovered.manifest) ||
        recovered.manifest.encoded_size > capacity_) {
        return false;
    }
    recovered.transaction_id.assign(record + FIELD_TRANSACTION_ID, ID_BYTES);
    recovered.next_offset = progress_recorded(static_cast<uint32_t>(recovered.manifest.encoded_size));
    out = recovered;
    return true;
}

}  // namespace object_store
}  // namespace obduck
