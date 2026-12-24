#pragma once

// Shared by the provisioning host tests: flash that loses power on command, a real Gauge
// bundle, and USB records through a real dispatcher. No test here carries a board.

#include "obduck/crypto/crypto.hpp"
#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/provisioning/bundle.hpp"
#include "obduck/provisioning/config_store.hpp"
#include "obduck/provisioning/staging_store.hpp"
#include "obduck/provisioning/usb_activator.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "pb_encode.h"

#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace obduck {
namespace provisioning {
namespace test_support {

constexpr std::size_t SLOT_BYTES = 12288;
constexpr std::size_t UNLIMITED = static_cast<std::size_t>(-1);
constexpr std::size_t FLASH_SECTOR = 4096;
const char* const GAUGE_HARDWARE = "waveshare-amoled-143";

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
class SimFlash : public StagingFlash {
public:
    SimFlash(std::size_t total, PowerBudget& power) : bytes_(total, 0xFF), power_(power) {}

    std::size_t total_bytes() const override {
        return bytes_.size();
    }

    std::size_t sector_bytes() const override {
        return FLASH_SECTOR;
    }

    bool erase_sector(std::size_t sector) override {
        if (sector * FLASH_SECTOR >= bytes_.size() || !power_.spend()) {
            return false;
        }
        std::memset(&bytes_[sector * FLASH_SECTOR], 0xFF, FLASH_SECTOR);
        return true;
    }

    bool program(std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (offset > bytes_.size() || length > bytes_.size() - offset) {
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
        if (offset > bytes_.size() || length > bytes_.size() - offset) {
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

    void flip_bit(std::size_t offset) {
        bytes_[offset] ^= 0x01u;
    }

    void copy_from(const SimFlash& other) {
        bytes_ = other.bytes_;
        illegal_programs = other.illegal_programs;
    }

    std::size_t illegal_programs = 0;

private:
    std::vector<uint8_t> bytes_;
    PowerBudget& power_;
};

// Two configuration slots over one simulated flash, sharing its power budget.
class SimSlots : public SlotStorage {
public:
    explicit SimSlots(SimFlash& flash) : flash_(flash) {}

    std::size_t slot_bytes() const override {
        return SLOT_BYTES;
    }

    bool erase(uint8_t slot) override {
        if (slot >= 2) {
            return false;
        }
        for (std::size_t sector = 0; sector < SLOT_BYTES / FLASH_SECTOR; sector = sector + 1) {
            if (!flash_.erase_sector(slot * (SLOT_BYTES / FLASH_SECTOR) + sector)) {
                return false;
            }
        }
        return true;
    }

    bool write(uint8_t slot, std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (slot >= 2 || offset > SLOT_BYTES || length > SLOT_BYTES - offset) {
            return false;
        }
        return flash_.program(slot * SLOT_BYTES + offset, data, length);
    }

    bool read(uint8_t slot, std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (slot >= 2 || offset > SLOT_BYTES || length > SLOT_BYTES - offset) {
            return false;
        }
        return flash_.read(slot * SLOT_BYTES + offset, out, length);
    }

private:
    SimFlash& flash_;
};

// SHA-256 for the dispatcher's digest interface, by buffering: the bundle is a few KB.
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

class GaugeDictionaryCheck : public DictionaryCheck {
public:
    bool is_canonical(const uint8_t* text, std::size_t length) const override {
        gauge_ui::SignalDictionary dictionary;
        return dictionary.parse(text, length) == gauge_ui::ParseStatus::OK;
    }
};

inline DeviceIdentity gauge_identity() {
    DeviceIdentity identity;
    identity.role = obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE;
    identity.hardware = GAUGE_HARDWARE;
    return identity;
}

inline std::string committed_dictionary() {
    const std::string path = std::string(vectors::testvectors_directory()) +
                             "/../generated/sigdict_canonical_v1.txt";
    std::ifstream file(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

inline void fill_pattern(uint8_t* out, std::size_t length, uint8_t seed) {
    for (std::size_t index = 0; index < length; index = index + 1) {
        out[index] = static_cast<uint8_t>(seed + index);
    }
}

struct TestIds {
    uint8_t project[16];
    uint8_t gauge[16];
    uint8_t hub[16];
    TestIds() {
        fill_pattern(project, 16, 0x10);
        fill_pattern(gauge, 16, 0x70);
        fill_pattern(hub, 16, 0x40);
    }
};

inline const TestIds& test_ids() {
    static const TestIds ids;
    return ids;
}

// `project` names another project than test_ids()'s, when given.
inline std::vector<uint8_t> gauge_bundle(uint32_t channel = 6, uint32_t revision = 2,
                                         const uint8_t* project = nullptr) {
    static Bundle bundle;
    bundle = obduck_provisioning_ProvisioningBundle_init_zero;
    bundle.format_version = 1;
    const TestIds& ids = test_ids();
    std::memcpy(bundle.project_id.bytes, project == nullptr ? ids.project : project, 16);
    bundle.project_id.size = 16;
    bundle.project_revision = revision;
    std::memcpy(bundle.device_id.bytes, ids.gauge, 16);
    bundle.device_id.size = 16;
    bundle.role = obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE;
    std::strcpy(bundle.hardware, GAUGE_HARDWARE);
    bundle.espnow_channel = channel;
    fill_pattern(bundle.broadcast_key.bytes, 32, 0x01);
    bundle.broadcast_key.size = 32;
    const std::string text = committed_dictionary();
    std::memcpy(bundle.signal_dictionary.bytes, text.data(), text.size());
    bundle.signal_dictionary.size = static_cast<pb_size_t>(text.size());
    std::memcpy(bundle.hub_device_id.bytes, ids.hub, 16);
    bundle.hub_device_id.size = 16;
    fill_pattern(bundle.hub_pair_root.bytes, 32, 0x21);
    bundle.hub_pair_root.size = 32;
    bundle.logical_address = 0x20;

    std::vector<uint8_t> out(obduck_provisioning_ProvisioningBundle_size + 16, 0);
    pb_ostream_t stream = pb_ostream_from_buffer(out.data(), out.size());
    pb_encode(&stream, obduck_provisioning_ProvisioningBundle_fields, &bundle);
    out.resize(stream.bytes_written);
    return out;
}

inline usb_protocol::BundleManifest gauge_manifest(const std::vector<uint8_t>& bundle,
                                                   uint32_t revision,
                                                   const uint8_t* project = nullptr) {
    const TestIds& ids = test_ids();
    usb_protocol::BundleManifest manifest;
    manifest.bundle_format_version = usb_protocol::SUPPORTED_BUNDLE_FORMAT_VERSION;
    manifest.target_device_id.assign(ids.gauge, 16);
    manifest.target_hardware.assign(GAUGE_HARDWARE);
    manifest.project_id.assign(project == nullptr ? ids.project : project, 16);
    manifest.project_revision = revision;
    manifest.encoded_size = bundle.size();
    manifest.decoded_size_limit = bundle.size();
    crypto::Sha256Digest digest{};
    crypto::sha256(bundle.data(), bundle.size(), digest);
    manifest.sha256.assign(digest.data(), digest.size());
    return manifest;
}

inline usb_protocol::TransactionId make_transaction_id(uint8_t seed) {
    usb_protocol::TransactionId id;
    uint8_t bytes[16];
    fill_pattern(bytes, 16, seed);
    id.assign(bytes, 16);
    return id;
}

// The outcome of one request: the preamble, and the raw payload for decoding the rest.
struct Exchange {
    bool answered = false;
    uint32_t status = 0xFFFFFFFFu;
    uint32_t detail = 0;
    std::string human_detail;
    std::vector<uint8_t> payload;

    bool ok() const {
        return answered && status == 0;
    }
};

// Sends one encoded request as a complete USB record through `dispatcher` and parses the
// reply. This is the long way round on purpose: it exercises the record framing every time.
inline Exchange exchange_record(usb_protocol::Dispatcher& dispatcher, usb_protocol::MessageType type,
                                uint32_t request_id, const std::vector<uint8_t>& payload) {
    using namespace usb_protocol;
    UsbHeader header;
    header.message_type = static_cast<uint16_t>(type);
    header.flags = FLAG_REQUEST;
    header.request_id = request_id;
    header.payload_length = static_cast<uint32_t>(payload.size());
    std::vector<uint8_t> wire(MAX_WIRE_RECORD_SIZE, 0);
    wire.resize(encode_record(header, payload.empty() ? nullptr : payload.data(), payload.size(),
                              wire.data(), wire.size()));

    static RecordReceiver receiver;
    receiver.reset();
    ReceiveOutcome request;
    for (const uint8_t byte : wire) {
        const ReceiveOutcome outcome = receiver.push(byte);
        if (outcome.status != ReceiveStatus::NEED_MORE) {
            request = outcome;
        }
    }
    PeerContext console;
    console.role = PeerRole::CONSOLE;
    console.transport_authenticated = true;
    const Dispatcher::Reply reply = dispatcher.handle(request, console);

    Exchange result;
    if (!reply.has_record) {
        return result;
    }
    static RecordReceiver reply_receiver;
    reply_receiver.reset();
    for (std::size_t index = 0; index < reply.record_length; index = index + 1) {
        const ReceiveOutcome outcome = reply_receiver.push(reply.record[index]);
        if (outcome.status != ReceiveStatus::RECORD) {
            continue;
        }
        result.answered = true;
        result.payload.assign(outcome.validation.payload,
                              outcome.validation.payload + outcome.validation.payload_length);
        ResponseStatus preamble;
        if (decode_response_preamble(outcome.validation.payload,
                                     outcome.validation.payload_length, preamble)) {
            result.status = preamble.status;
            result.detail = preamble.detail_code;
            result.human_detail.assign(preamble.human_detail.data(),
                                       preamble.human_detail.length());
        }
    }
    return result;
}

}  // namespace test_support
}  // namespace provisioning
}  // namespace obduck
