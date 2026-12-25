#pragma once

// The provisioning stores on ESP-IDF flash partitions. Device-only and deliberately thin:
// all the logic is in `provisioning`, against interfaces this implements.
//
// The partition labels are fixed; each application's partition table provides them. See
// fw_hub/partitions.csv for the layout and how it is sized from the bundle limit.

#include "obduck/provisioning/config_store.hpp"
#include "obduck/provisioning/staging_store.hpp"

#include "esp_partition.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace provisioning_flash {

constexpr const char* SLOT_A_LABEL = "prov_a";
constexpr const char* SLOT_B_LABEL = "prov_b";
constexpr const char* STAGING_LABEL = "prov_stage";

// The three partitions a provisioned device needs. Any of them missing or too small fails
// find_partitions(), and the application reports that as a storage fault instead of running
// with a store that does not exist.
struct Partitions {
    const esp_partition_t* slot_a = nullptr;
    const esp_partition_t* slot_b = nullptr;
    const esp_partition_t* staging = nullptr;
};

bool find_partitions(std::size_t min_slot_bytes, std::size_t min_staging_bytes, Partitions& out);

// A Gauge's display bundles (D-094): two display slots and the object staging slot, appended
// after prov_stage in fw_gauge/partitions.csv. The same storage classes serve them, and the
// same rule: any of them missing or too small fails, and the Gauge serves no object family.
constexpr const char* DISPLAY_SLOT_A_LABEL = "disp_a";
constexpr const char* DISPLAY_SLOT_B_LABEL = "disp_b";
constexpr const char* DISPLAY_STAGING_LABEL = "disp_stage";

bool find_display_partitions(std::size_t min_slot_bytes, std::size_t min_staging_bytes,
                             Partitions& out);

// provisioning::SlotStorage over two partitions, one per configuration slot.
class PartitionSlotStorage : public provisioning::SlotStorage {
public:
    PartitionSlotStorage(const esp_partition_t* slot_a, const esp_partition_t* slot_b);

    std::size_t slot_bytes() const override;
    bool erase(uint8_t slot) override;
    bool write(uint8_t slot, std::size_t offset, const uint8_t* data, std::size_t length) override;
    bool read(uint8_t slot, std::size_t offset, uint8_t* out, std::size_t length) const override;

private:
    const esp_partition_t* partition_for(uint8_t slot) const;

    const esp_partition_t* slot_a_;
    const esp_partition_t* slot_b_;
};

// provisioning::StagingFlash over the staging partition.
class PartitionStagingFlash : public provisioning::StagingFlash {
public:
    explicit PartitionStagingFlash(const esp_partition_t* partition);

    std::size_t total_bytes() const override;
    std::size_t sector_bytes() const override;
    bool erase_sector(std::size_t sector) override;
    bool program(std::size_t offset, const uint8_t* data, std::size_t length) override;
    bool read(std::size_t offset, uint8_t* out, std::size_t length) const override;

private:
    const esp_partition_t* partition_;
};

}  // namespace provisioning_flash
}  // namespace obduck
