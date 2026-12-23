// The staging slot in flash. The header explains the scheme and why it is power-safe.
//
// Three orderings carry the safety, and each is enforced in exactly one place:
//
//   1. Erase before write, record last. open_transaction() erases everything, then writes the
//      fixed record, and writes the record's digest last; a record is believed only when its
//      digest matches.
//   2. Data before the bits that claim it. record_progress() runs only after the chunk's
//      bytes reached flash, so every claimed byte is really there.
//   3. Invalidate before erasing. clear() erases the metadata sector first, which makes the
//      transaction gone at once, and only then the data sectors, so a cut in between can
//      never leave bytes with a record still pointing at them.

#include "obduck/provisioning/staging_store.hpp"

#include "obduck/crypto/crypto.hpp"

#include <cstring>

namespace obduck {
namespace provisioning {
namespace {

using usb_protocol::BundleManifest;
using usb_protocol::StagedTransaction;
using usb_protocol::TransactionId;

constexpr std::size_t RECORD_DIGEST_OFFSET = 0;
constexpr std::size_t RECORD_DIGEST_BYTES = 32;
constexpr std::size_t RECORD_BODY_OFFSET = 32;
constexpr std::size_t FIELD_MAGIC = 32;
constexpr std::size_t FIELD_FORMAT = 36;
constexpr std::size_t FIELD_TRANSACTION_ID = 40;
constexpr std::size_t FIELD_BUNDLE_FORMAT = 56;
constexpr std::size_t FIELD_REVISION = 60;
constexpr std::size_t FIELD_ENCODED_SIZE = 64;
constexpr std::size_t FIELD_DECODED_LIMIT = 72;
constexpr std::size_t FIELD_SHA256 = 80;
constexpr std::size_t FIELD_DEVICE_ID = 112;
constexpr std::size_t FIELD_PROJECT_ID = 129;
constexpr std::size_t FIELD_HARDWARE = 146;

constexpr std::size_t ID_BYTES = 16;
constexpr std::size_t SHA256_BYTES = 32;
constexpr std::size_t HARDWARE_BYTES = 32;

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

void put_u64(uint8_t* out, uint64_t value) {
    for (std::size_t index = 0; index < 8; index = index + 1) {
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

uint64_t get_u64(const uint8_t* in) {
    uint64_t value = 0;
    for (std::size_t index = 0; index < 8; index = index + 1) {
        value = value | (static_cast<uint64_t>(in[index]) << (8 * index));
    }
    return value;
}

void digest_record_body(const uint8_t* record, crypto::Sha256Digest& out) {
    crypto::sha256(record + RECORD_BODY_OFFSET, STAGING_RECORD_BYTES - RECORD_BODY_OFFSET, out);
}

// The byte holding bit `bit_count - 1`, when `bit_count` bits are cleared, LSB first within
// each byte: thermometer value of the byte at `byte_index` given bits [0, bit_count) cleared.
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

FlashStagingStore::FlashStagingStore(StagingFlash& flash, std::size_t max_bundle_bytes)
    : flash_(flash) {
    const std::size_t sector = flash_.sector_bytes();
    if (sector == 0 || sector <= STAGING_PROGRESS_OFFSET) {
        return;
    }
    const std::size_t total_sectors = flash_.total_bytes() / sector;
    if (total_sectors <= STAGING_METADATA_SECTORS) {
        return;
    }
    data_sectors_ = total_sectors - STAGING_METADATA_SECTORS;
    const std::size_t data_bytes = data_sectors_ * sector;
    // One progress bit per staged byte has to fit beside the record in the metadata sector.
    const std::size_t bitmap_limit = (sector - STAGING_PROGRESS_OFFSET) * 8;

    capacity_ = data_bytes;
    if (bitmap_limit < capacity_) {
        capacity_ = bitmap_limit;
    }
    if (max_bundle_bytes < capacity_) {
        capacity_ = max_bundle_bytes;
    }
}

bool FlashStagingStore::sector_is_erased(std::size_t sector) const {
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

bool FlashStagingStore::erase_metadata() {
    return sector_is_erased(0) || flash_.erase_sector(0);
}

bool FlashStagingStore::erase_data() {
    for (std::size_t sector = 0; sector < data_sectors_; sector = sector + 1) {
        const std::size_t sector_number = STAGING_METADATA_SECTORS + sector;
        if (!sector_is_erased(sector_number) && !flash_.erase_sector(sector_number)) {
            return false;
        }
    }
    return true;
}

void FlashStagingStore::boot() {
    StagedTransaction recovered;
    if (recover_transaction(recovered)) {
        // Saves the next record_progress() from re-programming bits that are already clear.
        progress_ = recovered.next_offset;
        return;
    }
    // Nothing valid is pending, so anything still in flash is debris a power cut left: a
    // half-written record, a stale record digest, or the bytes of a cleared bundle. Those
    // bytes are keys, and nothing else will ever erase them.
    erase_metadata();
    erase_data();
    progress_ = 0;
}

bool FlashStagingStore::clear() {
    if (capacity_ == 0) {
        return false;
    }
    // Rule 3: the record first. After this erase the transaction is gone, whatever happens
    // to the data sectors next.
    if (!erase_metadata() || !erase_data()) {
        return false;
    }
    progress_ = 0;
    return true;
}

bool FlashStagingStore::write(std::size_t offset, const uint8_t* data, std::size_t length) {
    if (capacity_ == 0 || offset > capacity_ || length > capacity_ - offset ||
        (data == nullptr && length != 0)) {
        return false;
    }
    if (length == 0) {
        return true;
    }
    const std::size_t base = STAGING_METADATA_SECTORS * flash_.sector_bytes();
    return flash_.program(base + offset, data, length);
}

bool FlashStagingStore::read(std::size_t offset, uint8_t* out, std::size_t length) const {
    if (capacity_ == 0 || offset > capacity_ || length > capacity_ - offset ||
        (out == nullptr && length != 0)) {
        return false;
    }
    if (length == 0) {
        return true;
    }
    const std::size_t base = STAGING_METADATA_SECTORS * flash_.sector_bytes();
    return flash_.read(base + offset, out, length);
}

bool FlashStagingStore::open_transaction(const TransactionId& transaction_id,
                                         const BundleManifest& manifest) {
    if (capacity_ == 0 || transaction_id.length() != ID_BYTES ||
        manifest.sha256.length() != SHA256_BYTES ||
        manifest.target_device_id.length() > ID_BYTES ||
        manifest.project_id.length() > ID_BYTES ||
        manifest.target_hardware.length() > HARDWARE_BYTES ||
        manifest.encoded_size > capacity_) {
        return false;
    }
    // Rule 1. Everything erased first: the previous transaction's record cannot be read any
    // more, and these bytes can be programmed without an erase of their own.
    if (!clear()) {
        return false;
    }

    uint8_t record[STAGING_RECORD_BYTES];
    std::memset(record, 0x00, sizeof(record));
    put_u32(record + FIELD_MAGIC, STAGING_MAGIC);
    put_u16(record + FIELD_FORMAT, STAGING_FORMAT);
    std::memcpy(record + FIELD_TRANSACTION_ID, transaction_id.data(), ID_BYTES);
    put_u32(record + FIELD_BUNDLE_FORMAT, manifest.bundle_format_version);
    put_u32(record + FIELD_REVISION, manifest.project_revision);
    put_u64(record + FIELD_ENCODED_SIZE, manifest.encoded_size);
    put_u64(record + FIELD_DECODED_LIMIT, manifest.decoded_size_limit);
    std::memcpy(record + FIELD_SHA256, manifest.sha256.data(), SHA256_BYTES);
    record[FIELD_DEVICE_ID] = static_cast<uint8_t>(manifest.target_device_id.length());
    std::memcpy(record + FIELD_DEVICE_ID + 1, manifest.target_device_id.data(),
                manifest.target_device_id.length());
    record[FIELD_PROJECT_ID] = static_cast<uint8_t>(manifest.project_id.length());
    std::memcpy(record + FIELD_PROJECT_ID + 1, manifest.project_id.data(),
                manifest.project_id.length());
    record[FIELD_HARDWARE] = static_cast<uint8_t>(manifest.target_hardware.length());
    std::memcpy(record + FIELD_HARDWARE + 1, manifest.target_hardware.data(),
                manifest.target_hardware.length());

    crypto::Sha256Digest digest{};
    digest_record_body(record, digest);

    if (!flash_.program(RECORD_BODY_OFFSET, record + RECORD_BODY_OFFSET,
                        STAGING_RECORD_BYTES - RECORD_BODY_OFFSET)) {
        return false;
    }
    if (!flash_.program(RECORD_DIGEST_OFFSET, digest.data(), RECORD_DIGEST_BYTES)) {
        return false;
    }
    progress_ = 0;
    return true;
}

bool FlashStagingStore::record_progress(uint32_t next_offset) {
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
        if (!flash_.program(STAGING_PROGRESS_OFFSET + byte_index, block, filled)) {
            return false;
        }
        byte_index = byte_index + filled;
    }
    progress_ = next_offset;
    return true;
}

uint32_t FlashStagingStore::progress_recorded(uint32_t limit) const {
    uint32_t bits = 0;
    uint8_t block[PROGRESS_BLOCK_BYTES];
    uint32_t byte_index = 0;
    while (bits < limit) {
        const uint32_t remaining_bytes = (limit - bits + 7) / 8;
        const std::size_t length =
            remaining_bytes < PROGRESS_BLOCK_BYTES ? remaining_bytes : PROGRESS_BLOCK_BYTES;
        if (!flash_.read(STAGING_PROGRESS_OFFSET + byte_index, block, length)) {
            return bits;
        }
        for (std::size_t index = 0; index < length; index = index + 1) {
            const uint8_t value = block[index];
            if (value == 0x00u) {
                bits = bits + 8;
                continue;
            }
            // The first zero bit tells where the run of cleared bits ends; a torn program
            // beyond a hole is not progress.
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

bool FlashStagingStore::recover_transaction(StagedTransaction& out) const {
    if (capacity_ == 0) {
        return false;
    }
    uint8_t record[STAGING_RECORD_BYTES];
    if (!flash_.read(0, record, sizeof(record))) {
        return false;
    }
    if (get_u32(record + FIELD_MAGIC) != STAGING_MAGIC ||
        get_u16(record + FIELD_FORMAT) != STAGING_FORMAT) {
        return false;
    }
    crypto::Sha256Digest digest{};
    digest_record_body(record, digest);
    if (std::memcmp(digest.data(), record + RECORD_DIGEST_OFFSET, RECORD_DIGEST_BYTES) != 0) {
        return false;
    }

    const uint64_t encoded_size = get_u64(record + FIELD_ENCODED_SIZE);
    const uint8_t device_id_length = record[FIELD_DEVICE_ID];
    const uint8_t project_id_length = record[FIELD_PROJECT_ID];
    const uint8_t hardware_length = record[FIELD_HARDWARE];
    if (encoded_size > capacity_ || device_id_length > ID_BYTES ||
        project_id_length > ID_BYTES || hardware_length > HARDWARE_BYTES) {
        return false;
    }

    out = StagedTransaction();
    out.transaction_id.assign(record + FIELD_TRANSACTION_ID, ID_BYTES);
    out.manifest.bundle_format_version = get_u32(record + FIELD_BUNDLE_FORMAT);
    out.manifest.target_device_id.assign(record + FIELD_DEVICE_ID + 1, device_id_length);
    out.manifest.target_hardware.assign(reinterpret_cast<const char*>(record + FIELD_HARDWARE + 1),
                                        hardware_length);
    out.manifest.project_id.assign(record + FIELD_PROJECT_ID + 1, project_id_length);
    out.manifest.project_revision = get_u32(record + FIELD_REVISION);
    out.manifest.encoded_size = encoded_size;
    out.manifest.decoded_size_limit = get_u64(record + FIELD_DECODED_LIMIT);
    out.manifest.sha256.assign(record + FIELD_SHA256, SHA256_BYTES);

    const uint32_t limit = static_cast<uint32_t>(encoded_size);
    out.next_offset = progress_recorded(limit);
    return true;
}

}  // namespace provisioning
}  // namespace obduck
