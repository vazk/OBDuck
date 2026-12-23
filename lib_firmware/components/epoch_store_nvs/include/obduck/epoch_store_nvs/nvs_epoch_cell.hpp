#pragma once

// DEVICE ONLY. One NVS key as an epoch_store::EpochCell.
//
// The mapping is the whole of this file's job, and it is the tri-state the sequencer
// depends on: ESP_OK is a value, ESP_ERR_NVS_NOT_FOUND is a cell never written, and every
// other result - a type mismatch, a corrupt entry, a handle that never opened - is a
// failure. Reading a failure as "never written" would restart the epoch at 1 and reuse every
// nonce of the first boot (wire/nonce.hpp).
//
// nvs_flash_init() is the application's to call, once, before this cell opens: Wi-Fi uses
// the same partition for its calibration data, so no component here owns the partition.
// Each user names its own namespace, so the epoch never shares a namespace with anything
// else in that partition.

#include "obduck/epoch_store/epoch_store.hpp"

#include "esp_err.h"
#include "nvs.h"

#include <cstdint>

namespace obduck {
namespace epoch_store_nvs {

class NvsEpochCell final : public epoch_store::EpochCell {
public:
    NvsEpochCell() = default;
    ~NvsEpochCell() override;

    // Opens `namespace_name` read-write and remembers `key`. Both are at most 15 characters,
    // NVS's limit. Returns the NVS error when the namespace cannot be opened.
    esp_err_t open(const char* namespace_name, const char* key);
    void close();

    epoch_store::CellRead read(uint16_t& value_out) override;
    bool write(uint16_t value) override;

    // The last NVS result from read() or write(), for the log line that explains a halt.
    esp_err_t last_error() const {
        return last_error_;
    }

private:
    nvs_handle_t handle_ = 0;
    bool open_ = false;
    char key_[16] = {};
    esp_err_t last_error_ = ESP_OK;
};

}  // namespace epoch_store_nvs
}  // namespace obduck
