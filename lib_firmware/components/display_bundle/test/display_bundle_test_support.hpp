#pragma once

// Shared by the display_bundle host tests: display slots on flash that loses power on command,
// a memory object staging slot, the class 17 fixture (display bundle format 2), and a Gauge's
// display stack assembled as product_stack will assemble it. No test here carries a board.

#include "obduck/crypto/crypto.hpp"
#include "obduck/display_bundle/display_store.hpp"
#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/vector_file.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace obduck {
namespace display_bundle {
namespace test_support {

constexpr std::size_t SLOT_BYTES = 0x8000;   // disp_a and disp_b, fw_gauge/partitions.csv
constexpr std::size_t FLASH_SECTOR = 4096;
constexpr std::size_t UNLIMITED = static_cast<std::size_t>(-1);

inline std::vector<uint8_t> hex_bytes(const std::string& text) {
    return vectors::require_bytes_from_hex(text);
}

class PowerBudget {
public:
    void set_budget(std::size_t budget) {
        budget_ = budget;
        spent_ = 0;
        powered_ = true;
    }

    // One unit per byte programmed and per sector erased. Once spent, the power stays off
    // until set_budget(), which is how a reboot is modelled.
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

// Two display slots as NOR flash: a program ANDs into the cell, an erase sets a sector to 0xFF.
class SimSlots : public provisioning::SlotStorage {
public:
    explicit SimSlots(PowerBudget& power) : bytes_(SLOT_BYTES * 2, 0xFF), power_(power) {}

    std::size_t slot_bytes() const override {
        return SLOT_BYTES;
    }

    bool erase(uint8_t slot) override {
        if (slot >= 2) {
            return false;
        }
        for (std::size_t sector = 0; sector < SLOT_BYTES / FLASH_SECTOR; sector = sector + 1) {
            if (!power_.spend()) {
                return false;
            }
            std::memset(&bytes_[slot * SLOT_BYTES + sector * FLASH_SECTOR], 0xFF, FLASH_SECTOR);
        }
        return true;
    }

    bool write(uint8_t slot, std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (slot >= 2 || offset > SLOT_BYTES || length > SLOT_BYTES - offset) {
            return false;
        }
        for (std::size_t index = 0; index < length; index = index + 1) {
            if (!power_.spend()) {
                return false;
            }
            uint8_t& cell = bytes_[slot * SLOT_BYTES + offset + index];
            if ((cell & data[index]) != data[index]) {
                illegal_programs = illegal_programs + 1;
            }
            cell = static_cast<uint8_t>(cell & data[index]);
        }
        return true;
    }

    bool read(uint8_t slot, std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (slot >= 2 || offset > SLOT_BYTES || length > SLOT_BYTES - offset) {
            return false;
        }
        std::memcpy(out, &bytes_[slot * SLOT_BYTES + offset], length);
        return true;
    }

    std::vector<uint8_t> image() const {
        return bytes_;
    }

    void restore(const std::vector<uint8_t>& image) {
        bytes_ = image;
    }

    uint8_t* raw(uint8_t slot) {
        return &bytes_[slot * SLOT_BYTES];
    }

    std::size_t illegal_programs = 0;

private:
    std::vector<uint8_t> bytes_;
    PowerBudget& power_;
};

// The object staging slot, in memory. Only what an activator reads is real.
class MemoryStaging : public usb_protocol::ObjectStagingStore {
public:
    void load(const std::vector<uint8_t>& bytes) {
        bytes_ = bytes;
    }

    std::size_t capacity() const override {
        return usb_protocol::MAX_DISPLAY_BUNDLE_BYTES;
    }
    bool clear() override {
        bytes_.clear();
        return true;
    }
    bool write(std::size_t, const uint8_t*, std::size_t) override {
        return false;
    }
    bool read(std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (fail_read || offset > bytes_.size() || length > bytes_.size() - offset) {
            return false;
        }
        if (length != 0) {
            std::memcpy(out, bytes_.data() + offset, length);
        }
        return true;
    }
    bool open_transaction(const usb_protocol::TransactionId&,
                          const usb_protocol::ObjectManifest&) override {
        return false;
    }
    bool record_progress(uint32_t) override {
        return false;
    }
    bool recover_transaction(usb_protocol::StagedObjectTransaction&) const override {
        return false;
    }

    bool fail_read = false;

private:
    std::vector<uint8_t> bytes_;
};

// The manifest docs/14 fixes for a display bundle: object_id and sha256 are the bytes' hash,
// the target is the bundle's own, decoded_size_limit equals encoded_size.
inline usb_protocol::ObjectManifest manifest_for(const std::vector<uint8_t>& bytes,
                                                 const uint8_t* device_id, const char* hardware,
                                                 uint32_t format_version = FORMAT_VERSION) {
    crypto::Sha256Digest digest{};
    crypto::sha256(bytes.data(), bytes.size(), digest);
    usb_protocol::ObjectManifest manifest;
    manifest.object_id.assign(digest.data(), digest.size());
    manifest.object_type = usb_protocol::OBJECT_TYPE_DISPLAY_BUNDLE;
    manifest.target_device_id.assign(device_id, DEVICE_ID_BYTES);
    manifest.target_hw.assign(hardware);
    manifest.format_version = format_version;
    manifest.encoded_size = bytes.size();
    manifest.decoded_size_limit = bytes.size();
    manifest.sha256.assign(digest.data(), digest.size());
    return manifest;
}

// A vector file whose strings may carry a \u escape above 0x7F, which vectors::load_vector()
// refuses: label_not_ascii's model holds a degree sign. So the file is read here and each such
// escape becomes its UTF-8 bytes, which the shared reader accepts inside a string, before the
// shared reader parses it. Nothing else about the file is touched.
inline vectors::JsonValue load_vector_with_utf8(const char* name) {
    const std::string path = std::string(vectors::testvectors_directory()) + "/" + name;
    std::ifstream file(path.c_str(), std::ios::binary);
    if (!file.is_open()) {
        std::fprintf(stderr, "cannot open %s\n", path.c_str());
        std::abort();
    }
    const std::string raw((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::string text;
    text.reserve(raw.size());
    for (std::size_t index = 0; index < raw.size(); index = index + 1) {
        if (raw[index] != '\\' || index + 1 >= raw.size()) {
            text.push_back(raw[index]);
            continue;
        }
        if (raw[index + 1] == 'u' && index + 6 <= raw.size()) {
            const unsigned long code = std::strtoul(raw.substr(index + 2, 4).c_str(), nullptr, 16);
            if (code >= 0x80 && code < 0x800) {
                text.push_back(static_cast<char>(0xC0 | (code >> 6)));
                text.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                index = index + 5;
                continue;
            }
            if (code >= 0x800 && (code < 0xD800 || code > 0xDFFF)) {
                text.push_back(static_cast<char>(0xE0 | (code >> 12)));
                text.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                text.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                index = index + 5;
                continue;
            }
        }
        // Any other escape, including an escaped backslash, is the shared reader's to read.
        text.push_back(raw[index]);
        text.push_back(raw[index + 1]);
        index = index + 1;
    }
    vectors::JsonValue root;
    std::string error;
    if (!vectors::parse_json(text, root, error)) {
        std::fprintf(stderr, "%s is not valid JSON: %s\n", path.c_str(), error.c_str());
        std::abort();
    }
    return root;
}

// The class 17 file, display_bundle_v2.json, and its fixture, loaded once per program.
struct Fixture {
    vectors::JsonValue root;
    std::string canonical;
    gauge_ui::SignalDictionary dictionary;

    Fixture() : root(load_vector_with_utf8("display_bundle_v2.json")) {
        canonical = root.at("fixture").at("dictionary").at("canonical_text").as_string();
        if (dictionary.parse(reinterpret_cast<const uint8_t*>(canonical.data()),
                             canonical.size()) != gauge_ui::ParseStatus::OK) {
            std::abort();
        }
    }

    const vectors::JsonValue& device(const std::string& name) const {
        return root.at("fixture").at("devices").at(name);
    }
};

inline const Fixture& fixture() {
    static const Fixture* const instance = new Fixture();
    return *instance;
}

inline uint32_t profile_number(const std::string& name) {
    if (name == "DISPLAY_PROFILE_UNSPECIFIED") return obduck_display_DisplayProfile_DISPLAY_PROFILE_UNSPECIFIED;
    if (name == "DISPLAY_PROFILE_WAVESHARE_143_SH8601") return obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_143_SH8601;
    if (name == "DISPLAY_PROFILE_WAVESHARE_143_CO5300") return obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_143_CO5300;
    if (name == "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1") return obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_164_CO5300_V1;
    if (name == "DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2") return obduck_display_DisplayProfile_DISPLAY_PROFILE_WAVESHARE_164_CO5300_V2;
    std::abort();
}

// A Gauge's display stack over one simulated flash, as product_stack wires it: one workspace,
// the store over the two slots, the activator and the status source. `reboot()` builds a fresh
// stack over the same flash and runs the boot selection again.
class GaugeRig {
public:
    explicit GaugeRig(const std::string& device_name = "gauge_143_co5300")
        : slots_(power_), workspace_(new DisplayBundleWorkspace()), layout_(new gauge_ui::DisplayLayout()) {
        const vectors::JsonValue& device = fixture().device(device_name);
        device_id_ = hex_bytes(device.at("device_id_hex").as_string());
        hardware_ = device.at("hardware").as_string();
        panel_ = profile_number(device.at("panel").as_string());
        reboot();
    }

    // A restart: the store and its seams are rebuilt over the same flash, the panel identifies
    // again, and the boot selection runs.
    bool reboot(bool provisioned = true) {
        power_.set_budget(UNLIMITED);
        target_.reset(new DisplayTarget());
        target_->set_configuration(provisioned ? device_id_.data() : nullptr, hardware_.c_str(),
                                   provisioned ? &fixture().dictionary : nullptr);
        store_.reset(new DisplayBundleStore(slots_, *workspace_));
        has_layout_ = store_->select_at_boot(*target_, *layout_);
        target_->set_display_profile(panel_);
        activator_.reset(new DisplayBundleActivator(*store_, *target_));
        status_.reset(new DisplayBundleStatus(*store_, *target_));
        return has_layout_;
    }

    usb_protocol::ObjectActivationResult install(const std::vector<uint8_t>& bytes) {
        staging_.load(bytes);
        return activator_->activate(staging_, bytes.size(),
                                    manifest_for(bytes, device_id_.data(), hardware_.c_str()));
    }

    usb_protocol::ObjectStatus status() const {
        usb_protocol::ObjectStatus out;
        status_->object_status(usb_protocol::OBJECT_TYPE_DISPLAY_BUNDLE, out);
        return out;
    }

    // Writes `bytes` to `slot` with `sequence`, bypassing every check: how a test puts a bundle
    // in flash that this build would refuse.
    void plant(uint8_t slot, const std::vector<uint8_t>& bytes, uint32_t sequence) {
        DisplaySlotStore raw(slots_, workspace_->slot_work, sizeof(workspace_->slot_work));
        if (raw.write(slot, bytes.data(), bytes.size(), sequence, FORMAT_VERSION) !=
            provisioning::StoreError::OK) {
            std::abort();
        }
    }

    PowerBudget& power() {
        return power_;
    }
    SimSlots& slots() {
        return slots_;
    }
    DisplayTarget& target() {
        return *target_;
    }
    DisplayBundleStore& store() {
        return *store_;
    }
    DisplayBundleActivator& activator() {
        return *activator_;
    }
    DisplayBundleWorkspace& workspace() {
        return *workspace_;
    }
    bool has_layout() const {
        return has_layout_;
    }
    const gauge_ui::DisplayLayout& layout() const {
        return *layout_;
    }
    const std::vector<uint8_t>& device_id() const {
        return device_id_;
    }
    const std::string& hardware() const {
        return hardware_;
    }
    uint32_t panel() const {
        return panel_;
    }

private:
    PowerBudget power_;
    SimSlots slots_;
    std::unique_ptr<DisplayBundleWorkspace> workspace_;
    std::unique_ptr<gauge_ui::DisplayLayout> layout_;
    std::unique_ptr<DisplayTarget> target_;
    std::unique_ptr<DisplayBundleStore> store_;
    std::unique_ptr<DisplayBundleActivator> activator_;
    std::unique_ptr<DisplayBundleStatus> status_;
    MemoryStaging staging_;
    std::vector<uint8_t> device_id_;
    std::string hardware_;
    uint32_t panel_ = 0;
    bool has_layout_ = false;
};

inline std::string sha_hex(const usb_protocol::Sha256& sha) {
    return vectors::hex_from_bytes(sha.data(), sha.length());
}

inline std::string sha_hex_of(const std::vector<uint8_t>& bytes) {
    crypto::Sha256Digest digest{};
    crypto::sha256(bytes.data(), bytes.size(), digest);
    return vectors::hex_from_bytes(digest.data(), digest.size());
}

}  // namespace test_support
}  // namespace display_bundle
}  // namespace obduck
