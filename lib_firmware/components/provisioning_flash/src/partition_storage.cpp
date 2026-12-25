#include "obduck/provisioning_flash/partition_storage.hpp"

#include "esp_partition.h"

namespace obduck {
namespace provisioning_flash {

namespace {

constexpr std::size_t FLASH_SECTOR_BYTES = 4096;

const esp_partition_t* find_by_label(const char* label) {
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, label);
}

bool find_three(const char* slot_a, const char* slot_b, const char* staging,
                std::size_t min_slot_bytes, std::size_t min_staging_bytes, Partitions& out) {
    out.slot_a = find_by_label(slot_a);
    out.slot_b = find_by_label(slot_b);
    out.staging = find_by_label(staging);
    if (out.slot_a == nullptr || out.slot_b == nullptr || out.staging == nullptr) {
        return false;
    }
    return out.slot_a->size >= min_slot_bytes && out.slot_b->size >= min_slot_bytes &&
           out.staging->size >= min_staging_bytes;
}

}  // namespace

bool find_partitions(std::size_t min_slot_bytes, std::size_t min_staging_bytes, Partitions& out) {
    return find_three(SLOT_A_LABEL, SLOT_B_LABEL, STAGING_LABEL, min_slot_bytes,
                      min_staging_bytes, out);
}

bool find_display_partitions(std::size_t min_slot_bytes, std::size_t min_staging_bytes,
                             Partitions& out) {
    return find_three(DISPLAY_SLOT_A_LABEL, DISPLAY_SLOT_B_LABEL, DISPLAY_STAGING_LABEL,
                      min_slot_bytes, min_staging_bytes, out);
}

PartitionSlotStorage::PartitionSlotStorage(const esp_partition_t* slot_a,
                                           const esp_partition_t* slot_b)
    : slot_a_(slot_a), slot_b_(slot_b) {}

const esp_partition_t* PartitionSlotStorage::partition_for(uint8_t slot) const {
    return slot == 0 ? slot_a_ : slot_b_;
}

std::size_t PartitionSlotStorage::slot_bytes() const {
    return slot_a_->size < slot_b_->size ? slot_a_->size : slot_b_->size;
}

bool PartitionSlotStorage::erase(uint8_t slot) {
    const esp_partition_t* partition = partition_for(slot);
    return partition != nullptr &&
           esp_partition_erase_range(partition, 0, partition->size) == ESP_OK;
}

bool PartitionSlotStorage::write(uint8_t slot, std::size_t offset, const uint8_t* data,
                                 std::size_t length) {
    const esp_partition_t* partition = partition_for(slot);
    return partition != nullptr && esp_partition_write(partition, offset, data, length) == ESP_OK;
}

bool PartitionSlotStorage::read(uint8_t slot, std::size_t offset, uint8_t* out,
                                std::size_t length) const {
    const esp_partition_t* partition = partition_for(slot);
    return partition != nullptr && esp_partition_read(partition, offset, out, length) == ESP_OK;
}

PartitionStagingFlash::PartitionStagingFlash(const esp_partition_t* partition)
    : partition_(partition) {}

std::size_t PartitionStagingFlash::total_bytes() const {
    return partition_->size;
}

std::size_t PartitionStagingFlash::sector_bytes() const {
    return FLASH_SECTOR_BYTES;
}

bool PartitionStagingFlash::erase_sector(std::size_t sector) {
    return esp_partition_erase_range(partition_, sector * FLASH_SECTOR_BYTES,
                                     FLASH_SECTOR_BYTES) == ESP_OK;
}

bool PartitionStagingFlash::program(std::size_t offset, const uint8_t* data, std::size_t length) {
    return esp_partition_write(partition_, offset, data, length) == ESP_OK;
}

bool PartitionStagingFlash::read(std::size_t offset, uint8_t* out, std::size_t length) const {
    return esp_partition_read(partition_, offset, out, length) == ESP_OK;
}

}  // namespace provisioning_flash
}  // namespace obduck
