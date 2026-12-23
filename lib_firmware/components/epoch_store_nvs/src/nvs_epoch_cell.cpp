#include "obduck/epoch_store_nvs/nvs_epoch_cell.hpp"

#include <cstring>

namespace obduck {
namespace epoch_store_nvs {

NvsEpochCell::~NvsEpochCell() {
    close();
}

esp_err_t NvsEpochCell::open(const char* namespace_name, const char* key) {
    close();
    if (namespace_name == nullptr || key == nullptr || std::strlen(key) >= sizeof(key_)) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t err = nvs_open(namespace_name, NVS_READWRITE, &handle_);
    if (err != ESP_OK) {
        return err;
    }
    std::strncpy(key_, key, sizeof(key_) - 1);
    open_ = true;
    return ESP_OK;
}

void NvsEpochCell::close() {
    if (open_) {
        nvs_close(handle_);
        open_ = false;
    }
}

epoch_store::CellRead NvsEpochCell::read(uint16_t& value_out) {
    if (!open_) {
        last_error_ = ESP_ERR_INVALID_STATE;
        return epoch_store::CellRead::FAILED;
    }
    uint16_t value = 0;
    last_error_ = nvs_get_u16(handle_, key_, &value);
    if (last_error_ == ESP_OK) {
        value_out = value;
        return epoch_store::CellRead::VALUE;
    }
    if (last_error_ == ESP_ERR_NVS_NOT_FOUND) {
        return epoch_store::CellRead::ABSENT;
    }
    return epoch_store::CellRead::FAILED;
}

bool NvsEpochCell::write(uint16_t value) {
    if (!open_) {
        last_error_ = ESP_ERR_INVALID_STATE;
        return false;
    }
    last_error_ = nvs_set_u16(handle_, key_, value);
    if (last_error_ != ESP_OK) {
        return false;
    }
    // nvs_set_* may sit in a write cache until commit; "durable" is the commit.
    last_error_ = nvs_commit(handle_);
    return last_error_ == ESP_OK;
}

}  // namespace epoch_store_nvs
}  // namespace obduck
