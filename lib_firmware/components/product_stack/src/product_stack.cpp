#include "obduck/product_stack/product_stack.hpp"

#include "obduck/crypto/crypto.hpp"
#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/provisioning/buffered_digest.hpp"
#include "obduck/provisioning/config_store.hpp"
#include "obduck/provisioning/device_state.hpp"
#include "obduck/provisioning/staging_store.hpp"
#include "obduck/provisioning/usb_activator.hpp"
#include "obduck/provisioning_flash/partition_storage.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_transport/product_pump.hpp"

#include "bootloader_random.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"

#include <cstring>
#include <new>

namespace obduck {
namespace product_stack {
namespace {

const char* TAG = "product_stack";

// The largest bundle nanopb will decode, per schema/provisioning.options.
constexpr std::size_t MAX_BUNDLE_BYTES = obduck_provisioning_ProvisioningBundle_size;

// Must agree with each application's partitions.csv. A slot is the bundle plus the store's
// header; staging is one metadata sector plus enough data sectors for one bundle.
constexpr std::size_t SECTOR_BYTES = 4096;
constexpr std::size_t SLOT_MIN_BYTES = provisioning::SLOT_PAYLOAD_OFFSET + MAX_BUNDLE_BYTES;
constexpr std::size_t STAGING_MIN_BYTES = SECTOR_BYTES + MAX_BUNDLE_BYTES;
static_assert(SLOT_MIN_BYTES <= 3 * SECTOR_BYTES, "partitions.csv: prov_a and prov_b are 3 sectors");
static_assert(STAGING_MIN_BYTES <= 4 * SECTOR_BYTES, "partitions.csv: prov_stage is 4 sectors");

constexpr std::size_t STREAM_BYTES = 4096;
constexpr uint32_t PUMP_STACK_BYTES = 8192;
constexpr UBaseType_t PUMP_PRIORITY = 5;

// The canonical parser behind the DictionaryCheck interface. It lives in gauge_ui because the
// Gauge's renderer needs it most; the Hub needs the check as much. D-068 made it injectable so
// `provisioning` itself would not depend on a display component, and this is the one place
// outside the host tests where the two are put together.
class DictionaryParser : public provisioning::DictionaryCheck {
public:
    bool is_canonical(const uint8_t* text, std::size_t length) const override {
        return dictionary_.parse(text, length) == gauge_ui::ParseStatus::OK;
    }

private:
    mutable gauge_ui::SignalDictionary dictionary_;
};

template <typename Type>
struct Storage {
    alignas(Type) unsigned char bytes[sizeof(Type)];
    Type* get() {
        return reinterpret_cast<Type*>(bytes);
    }
};

Storage<provisioning_flash::PartitionSlotStorage> slot_storage;
Storage<provisioning_flash::PartitionStagingFlash> staging_flash;
Storage<provisioning::ConfigStore> config_store;
Storage<provisioning::FlashStagingStore> staging_store;
Storage<provisioning::UsbBundleActivator> activator_storage;
Storage<provisioning::BufferedSha256Digest> digest_storage;
Storage<usb_protocol::Dispatcher> dispatcher_storage;
Storage<usb_transport::ProductSession> session_storage;
Storage<usb_transport::ProductPump> pump_storage;

DictionaryParser dictionary_check;
// The device's one command target: this boot's nonce, the one Hello and GetStatus report, and
// the boot-scoped result cache ExecuteCommand uses (D-045, D-082).
boot_identity::CommandTarget command_target_instance;
usb_transport::ProductPump* pump = nullptr;
usb_protocol::Dispatcher* dispatcher = nullptr;

// PSRAM when the board has it, otherwise internal RAM. These are the working copies of a
// bundle - read at boot and during a commit - and a Gauge's internal RAM is spoken for by
// its DMA display buffers. esp_flash copies from external RAM through its own temporary
// buffer, so a flash write from one of these is safe (esp_flash_api.c: direct_write).
void* allocate_large(std::size_t bytes) {
    void* memory = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (memory == nullptr) {
        memory = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return memory;
}

provisioning::DeviceIdentity identity_from(const Config& config) {
    provisioning::DeviceIdentity identity;
    identity.role = config.bundle_role;
    identity.hardware = config.hardware;
    return identity;
}

usb_protocol::DeviceState device_state_from_chip(const Config& config) {
    usb_protocol::DeviceState state;
    state.kind = config.device_kind;
    state.hardware_revision.assign(config.hardware);

    // A version string longer than the field is shortened rather than reported as nothing:
    // it identifies a build to a person, not to any logic.
    const char* version = esp_app_get_description()->version;
    std::size_t length = 0;
    while (version[length] != '\0' && length < usb_protocol::VersionString::MAX_CHARS) {
        length = length + 1;
    }
    state.firmware_version.assign(version, length);

    // The factory Wi-Fi station MAC, the identity a project binds a device to (docs/17).
    uint8_t mac[6] = {};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
        state.factory_wifi_mac.assign(mac, sizeof(mac));
    } else {
        state.storage_fault = true;
    }

    // A fresh random identity for this boot (D-045). Before the radio is on the ESP32-S3's
    // RNG is only pseudo-random, so the ADC noise source is enabled for this one draw.
    uint8_t nonce[usb_protocol::BootNonce::MAX_BYTES];
    bootloader_random_enable();
    esp_fill_random(nonce, sizeof(nonce));
    bootloader_random_disable();
    state.boot_nonce.assign(nonce, sizeof(nonce));
    return state;
}

}  // namespace

bool start(const Config& config) {
    usb_protocol::DeviceState state = device_state_from_chip(config);
    boot_identity::BootNonce boot_nonce = {};
    std::memcpy(boot_nonce.data(), state.boot_nonce.data(),
                state.boot_nonce.length() < boot_nonce.size() ? state.boot_nonce.length()
                                                              : boot_nonce.size());
    if (!command_target_instance.begin_boot(boot_nonce)) {
        // An all-zero draw: the target reports a fault and accepts no command (D-045).
        ESP_LOGE(TAG, "no boot identity: every command will be refused");
    }
    const provisioning::DeviceIdentity identity = identity_from(config);

    auto* store_work = static_cast<uint8_t*>(
        allocate_large(provisioning::SLOT_HEADER_BYTES + MAX_BUNDLE_BYTES));
    auto* bundle_buffer = static_cast<uint8_t*>(allocate_large(MAX_BUNDLE_BYTES));
    auto* digest_buffer = static_cast<uint8_t*>(allocate_large(MAX_BUNDLE_BYTES));
    auto* decoded_bundle = static_cast<provisioning::Bundle*>(allocate_large(sizeof(provisioning::Bundle)));
    if (store_work == nullptr || bundle_buffer == nullptr || digest_buffer == nullptr ||
        decoded_bundle == nullptr) {
        ESP_LOGE(TAG, "out of memory for the provisioning buffers");
        return false;
    }

    auto* digest = new (digest_storage.get())
        provisioning::BufferedSha256Digest(digest_buffer, MAX_BUNDLE_BYTES);

    provisioning_flash::Partitions partitions;
    bool active = false;
    provisioning::ConfigStore* store = nullptr;
    provisioning::FlashStagingStore* staging = nullptr;
    provisioning::UsbBundleActivator* activator = nullptr;
    if (provisioning_flash::find_partitions(SLOT_MIN_BYTES, STAGING_MIN_BYTES, partitions)) {
        auto* slots = new (slot_storage.get())
            provisioning_flash::PartitionSlotStorage(partitions.slot_a, partitions.slot_b);
        store = new (config_store.get()) provisioning::ConfigStore(
            *slots, store_work, provisioning::SLOT_HEADER_BYTES + MAX_BUNDLE_BYTES);
        store->recover();

        auto* flash = new (staging_flash.get()) provisioning_flash::PartitionStagingFlash(partitions.staging);
        staging = new (staging_store.get()) provisioning::FlashStagingStore(*flash, MAX_BUNDLE_BYTES);
        staging->boot();

        activator = new (activator_storage.get()) provisioning::UsbBundleActivator(
            *store, dictionary_check, identity, bundle_buffer, MAX_BUNDLE_BYTES, *decoded_bundle);
        active = provisioning::load_active_configuration(*store, dictionary_check, identity,
                                                         bundle_buffer, MAX_BUNDLE_BYTES,
                                                         *decoded_bundle, state);
    } else {
        // Hello still answers and reports the fault; provisioning is refused by name.
        state.storage_fault = true;
        ESP_LOGE(TAG, "provisioning partitions missing or too small: flash this image's table");
    }

    // Before the product task exists, so nothing can commit over the bundle being read.
    if (config.on_configuration != nullptr) {
        BootConfiguration boot;
        boot.bundle = active ? decoded_bundle : nullptr;
        boot.state = &state;
        config.on_configuration(boot, config.configuration_context);
    }

    usb_protocol::DispatcherConfig dispatcher_config;
    dispatcher_config.origin = usb_protocol::TransportOrigin::LOCAL_USB;
    dispatcher_config.device = state;
    dispatcher_config.staging = staging;
    dispatcher_config.digest = digest;
    dispatcher_config.activator = activator;
    dispatcher_config.status_source = config.status_source;
    if (config.command_executor != nullptr) {
        dispatcher_config.command_target = &command_target_instance;
        dispatcher_config.command_executor = config.command_executor;
    }
    dispatcher = new (dispatcher_storage.get()) usb_protocol::Dispatcher(dispatcher_config);

    auto* session = new (session_storage.get()) usb_transport::ProductSession(*dispatcher, *config.output);
    pump = new (pump_storage.get()) usb_transport::ProductPump(*session, *config.output);
    if (!pump->start(config.task_name, STREAM_BYTES, PUMP_STACK_BYTES, PUMP_PRIORITY)) {
        ESP_LOGE(TAG, "could not start the product task");
        pump = nullptr;
        return false;
    }
    return true;
}

void received(const uint8_t* bytes, std::size_t length) {
    if (pump != nullptr) {
        pump->received(bytes, length);
    }
}

void line_state(bool connected) {
    if (pump != nullptr) {
        pump->line_state(connected);
    }
}

boot_identity::CommandTarget* command_target() {
    return pump == nullptr ? nullptr : &command_target_instance;
}

usb_protocol::TelemetryPublisher* telemetry() {
    return pump == nullptr ? nullptr : &dispatcher->telemetry();
}

bool telemetry_subscribed() {
    return pump != nullptr && dispatcher->telemetry_subscribed();
}

uint32_t telemetry_granted_hz() {
    return pump == nullptr ? 0 : dispatcher->granted_hz();
}

}  // namespace product_stack
}  // namespace obduck
