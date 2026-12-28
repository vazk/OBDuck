#pragma once

// Shared by the object_store host tests: NOR flash that loses power on command, and SHA-256 for
// the dispatcher's digest seam. The same model as provisioning's test support, kept here so
// these tests do not link the provisioning tests' Gauge dictionary.

#include "obduck/crypto/crypto.hpp"
#include "obduck/object_store/flash_object_staging_store.hpp"
#include "obduck/provisioning/staging_store.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"

#include <cstring>
#include <vector>

namespace obduck {
namespace object_store {
namespace test_support {

constexpr std::size_t UNLIMITED = static_cast<std::size_t>(-1);
constexpr std::size_t FLASH_SECTOR = 4096;

class PowerBudget {
public:
    void set_budget(std::size_t budget) {
        budget_ = budget;
        spent_ = 0;
        powered_ = true;
    }

    // One unit per byte programmed and per sector erased. When the budget is gone the power
    // stays off until set_budget, which is how a reboot is modelled.
    bool spend() {
        if (!powered_ || spent_ >= budget_) {
            powered_ = false;
            return false;
        }
        spent_ = spent_ + 1;
        return true;
    }

    std::size_t spent() const {
        return spent_;
    }

private:
    std::size_t budget_ = UNLIMITED;
    std::size_t spent_ = 0;
    bool powered_ = true;
};

// NOR flash in memory. Programming ANDs into the cell, and an erase resets a sector to 0xFF.
class SimFlash : public provisioning::StagingFlash {
public:
    SimFlash(std::size_t total, PowerBudget& power) : bytes_(total, 0xFF), power_(power) {}

    std::size_t total_bytes() const override {
        return bytes_.size();
    }

    std::size_t sector_bytes() const override {
        return FLASH_SECTOR;
    }

    bool erase_sector(std::size_t sector) override {
        if (sector * FLASH_SECTOR >= bytes_.size() || fail_erase || !power_.spend()) {
            return false;
        }
        std::memset(&bytes_[sector * FLASH_SECTOR], 0xFF, FLASH_SECTOR);
        erases = erases + 1;
        return true;
    }

    bool program(std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (offset > bytes_.size() || length > bytes_.size() - offset || fail_program) {
            return false;
        }
        for (std::size_t index = 0; index < length; index = index + 1) {
            if (!power_.spend()) {
                return false;
            }
            uint8_t& cell = bytes_[offset + index];
            // A program can only clear bits. Asking for a 1 where a 0 already is means the
            // store wrote over something it should have erased first.
            if ((cell & data[index]) != data[index]) {
                illegal_programs = illegal_programs + 1;
            }
            cell = static_cast<uint8_t>(cell & data[index]);
        }
        return true;
    }

    bool read(std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (offset > bytes_.size() || length > bytes_.size() - offset || fail_read) {
            return false;
        }
        std::memcpy(out, &bytes_[offset], length);
        return true;
    }

    bool is_erased() const {
        for (const uint8_t byte : bytes_) {
            if (byte != 0xFF) {
                return false;
            }
        }
        return true;
    }

    // Storage that lost a byte or a bit, outside any program or erase.
    void invert_byte(std::size_t offset) {
        bytes_[offset] = static_cast<uint8_t>(bytes_[offset] ^ 0xFFu);
    }

    void flip_bit(std::size_t offset) {
        bytes_[offset] ^= 0x01u;
    }

    // Sets a byte as an unrelated writer would, ignoring NOR rules: debris for the scrub tests.
    void poke(std::size_t offset, uint8_t value) {
        bytes_[offset] = value;
    }

    uint8_t peek(std::size_t offset) const {
        return bytes_[offset];
    }

    std::size_t illegal_programs = 0;
    std::size_t erases = 0;
    bool fail_erase = false;
    bool fail_program = false;
    bool fail_read = false;

private:
    std::vector<uint8_t> bytes_;
    PowerBudget& power_;
};

// SHA-256 for the dispatcher's digest interface, by buffering: an object is a few KB.
class Sha256Staged : public usb_protocol::Digest {
public:
    void reset() override {
        data_.clear();
    }
    void update(const uint8_t* data, std::size_t length) override {
        data_.insert(data_.end(), data, data + length);
    }
    void finish(uint8_t* out_32) override {
        crypto::Sha256Digest digest{};
        crypto::sha256(data_.data(), data_.size(), digest);
        std::memcpy(out_32, digest.data(), digest.size());
    }

private:
    std::vector<uint8_t> data_;
};

inline usb_protocol::Sha256 sha256_of(const std::vector<uint8_t>& data) {
    crypto::Sha256Digest digest{};
    crypto::sha256(data.data(), data.size(), digest);
    usb_protocol::Sha256 sha;
    sha.assign(digest.data(), digest.size());
    return sha;
}

// Flash for a staging slot of `max_object_bytes`: the metadata sectors and the data sectors.
inline std::size_t staging_flash_bytes(std::size_t max_object_bytes) {
    return FLASH_SECTOR * (OBJECT_STAGING_METADATA_SECTORS +
                           (max_object_bytes + FLASH_SECTOR - 1) / FLASH_SECTOR);
}

}  // namespace test_support
}  // namespace object_store
}  // namespace obduck
