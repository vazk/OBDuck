// The receive-only Bridge (device B) application entry point. MVP-PLAN.md step 4b, D-069.
//
// It receives the Hub's group-authenticated RT broadcast, decodes it against its provisioned
// dictionary, and serves it to the Console as SubscribeTelemetry and TelemetryEvent over the
// built-in USB port. It transmits nothing on the radio, relays nothing, provisions nothing, and
// holds no pair root, roster or project_admin_key.
//
// Keep this file thin. It wires these together and decides nothing:
//
//   ESP-NOW  ->  EspNowReceiveLink  ->  radio_session (authenticate, replay, decode)
//            ->  bridge_rx (bind, freshness)  <-  telemetry task  ->  product_stack  ->  USB
//
// Every rule lives in a host-tested component: bridge_rx's tests drive the Hub's real publisher
// into it over link_loopback, loss and a held group included. What is here is the device glue.
//
// NO RADIO SEND PATH. The link is EspNowReceiveLink, which has none, and the radio session's
// sequencer is never started, so even a send that reached it would be refused before a nonce
// was spent. tools/ci/build_firmware.sh checks the image for esp_now_send.

#include "bridge_usb.hpp"

#include "obduck/bridge_rx/bridge_rx.hpp"
#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/link_espnow/espnow_receive_link.hpp"
#include "obduck/product_stack/product_stack.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "provisioning.pb.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include <cstring>

namespace {

using namespace obduck;

const char* TAG = "bridge";

// The V1 Bridge's pairwise links (V1-B1) are encrypted ESP-NOW peers: the Hub and eight Gauges,
// as many as the session's peer table holds. This build installs none yet. ESP-IDF's default
// allows 7; sdkconfig.defaults sets 9. A stale sdkconfig that overrode it would build a Bridge
// whose eighth peer the link refused, so the build refuses it, as fw_hub's does.
static_assert(CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM >= radio_session::MAX_CTL_PEERS,
              "CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM must hold every peer of a full table; "
              "delete a stale sdkconfig so sdkconfig.defaults applies");

// The hardware string a provisioning bundle's `hardware` field must equal. Hello reports it in
// `hardware_revision`, which holds 24 characters.
const char* const HARDWARE_STRING = "obduck-bridge-mvp";

constexpr uint32_t STATUS_PERIOD_MS = 5000;
// The product task services the USB port every 20 ms, so events faster than that would only
// replace each other.
constexpr uint32_t MIN_EVENT_PERIOD_MS = 20;
constexpr uint32_t IDLE_PERIOD_MS = 100;
constexpr uint32_t TELEMETRY_STACK_BYTES = 4096;
constexpr UBaseType_t TELEMETRY_PRIORITY = 4;
constexpr uint32_t STATUS_STACK_BYTES = 4096;
constexpr UBaseType_t STATUS_PRIORITY = 2;

// Copied at boot from the active bundle; see product_stack::BootConfiguration.
struct Copied {
    bool provisioned = false;
    bool dictionary_parsed = false;
    gauge_ui::ParseStatus parse_status = gauge_ui::ParseStatus::INVALID_ARGUMENT;
    uint8_t channel = 0;
    uint32_t project_revision = 0;
    radio_session::SessionConfig session;
};

Copied g_config;

uint32_t now_ms() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

// The provisioned dictionary, parsed at boot and bound only by the Hub's beacon (invariant 1).
gauge_ui::SignalDictionary g_dictionary;
link_espnow::EspNowReceiveLink g_link;
// Never started: the Bridge protects nothing, so it has no epoch and can issue no nonce.
wire::NonceSequencer g_sequencer;
radio_session::RadioSession g_session(g_link, g_sequencer);
bridge_rx::BridgeReceiver g_receiver(g_dictionary, &now_ms);

// The radio's delivery task and the telemetry task both touch the receiver.
SemaphoreHandle_t g_lock = nullptr;
StaticSemaphore_t g_lock_storage;
bool g_radio_running = false;

#if CONFIG_OBDUCK_BRIDGE_USB_LOG
// The diagnostics build has no product port; the stack still loads the configuration.
class DiscardOutput final : public usb_transport::ByteOutput {
public:
    bool queue(const uint8_t* bytes, std::size_t length) override {
        (void)bytes;
        (void)length;
        return true;
    }
    void flush() override {}
};
DiscardOutput g_discard;
#endif

class LiveStatus final : public usb_protocol::StatusSource {
public:
    usb_protocol::LiveStatus live_status() const override {
        usb_protocol::LiveStatus live;
        live.uptime_us = static_cast<uint64_t>(esp_timer_get_time());
        if (!g_radio_running || g_lock == nullptr) {
            return live;
        }
        xSemaphoreTake(g_lock, portMAX_DELAY);
        // streaming: the Hub's RT is arriving under the bound dictionary. A dictionary the
        // Hub's beacon contradicts is a configuration fault: re-provision one of them.
        live.streaming = g_receiver.receiving(now_ms());
        live.configuration_fault = g_receiver.binding() == bridge_rx::Binding::DICTIONARY_MISMATCH;
        xSemaphoreGive(g_lock);
        return live;
    }
};

LiveStatus g_status;

template <std::size_t N, typename BytesField>
void copy_field(std::array<uint8_t, N>& out, const BytesField& field) {
    out.fill(0);
    std::memcpy(out.data(), field.bytes, field.size < N ? field.size : N);
}

void on_configuration(const product_stack::BootConfiguration& configuration, void* context) {
    (void)context;
    g_config = Copied();
    const provisioning::Bundle* bundle = configuration.bundle;
    if (bundle == nullptr) {
        return;
    }
    g_config.provisioned = true;
    g_config.channel = static_cast<uint8_t>(bundle->espnow_channel);
    g_config.project_revision = bundle->project_revision;
    g_config.session.own_address = bridge_rx::BRIDGE_ADDRESS;
    copy_field(g_config.session.project_id, bundle->project_id);
    copy_field(g_config.session.own_device_id, bundle->device_id);
    copy_field(g_config.session.broadcast_key, bundle->broadcast_key);
    // Parsed here, before a commit can reuse the bundle's storage. The bytes parsed are the
    // bytes hashed, so the identity the Hub's beacon is compared with is this text's.
    g_config.parse_status =
        g_dictionary.parse(bundle->signal_dictionary.bytes, bundle->signal_dictionary.size);
    g_config.dictionary_parsed = g_config.parse_status == gauge_ui::ParseStatus::OK;
}

void locked_receive(void* context, const link::Frame& frame) {
    (void)context;
    xSemaphoreTake(g_lock, portMAX_DELAY);
    g_session.receive(frame);
    xSemaphoreGive(g_lock);
}

void telemetry_task(void*) {
    static usb_protocol::TelemetryEvent event;
    while (true) {
        const uint32_t hz = product_stack::telemetry_granted_hz();
        uint32_t period = hz == 0 ? IDLE_PERIOD_MS : 1000u / hz;
        if (period < MIN_EVENT_PERIOD_MS) {
            period = MIN_EVENT_PERIOD_MS;
        }
        vTaskDelay(pdMS_TO_TICKS(period) == 0 ? 1 : pdMS_TO_TICKS(period));
        usb_protocol::TelemetryPublisher* publisher = product_stack::telemetry();
        if (publisher == nullptr || !product_stack::telemetry_subscribed()) {
            continue;
        }
        xSemaphoreTake(g_lock, portMAX_DELAY);
        g_receiver.build_event(now_ms(), event);
        xSemaphoreGive(g_lock);
        publisher->publish(event);
    }
}

void status_task(void*) {
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(STATUS_PERIOD_MS));
        xSemaphoreTake(g_lock, portMAX_DELAY);
        const uint32_t now = now_ms();
        const bridge_rx::Binding binding = g_receiver.binding();
        const bool receiving = g_receiver.receiving(now);
        const bridge_rx::ReceiverCounters counters = g_receiver.counters();
        const radio_session::Counters session = g_session.counters();
        const link::Address hub = g_receiver.hub_mac();
        const uint32_t hub_revision = g_receiver.hub_revision();
        xSemaphoreGive(g_lock);
        const link_espnow::ReceiveStats link = g_link.stats();
        ESP_LOGI(TAG,
                 "%s, %s; hub %02x:%02x:%02x:%02x:%02x:%02x revision %lu (own %lu); rt %lu, "
                 "groups %lu, beacons %lu/%lu; dropped unbound %lu, not hub %lu, out of order %lu; "
                 "refused %lu (bad tag %lu, replay %lu); link rx %lu, queue full %lu, rssi %ld, "
                 "sends refused %lu; usb subscriber %s",
                 bridge_rx::binding_name(binding), receiving ? "receiving" : "nothing fresh",
                 hub[0], hub[1], hub[2], hub[3], hub[4], hub[5],
                 static_cast<unsigned long>(hub_revision),
                 static_cast<unsigned long>(g_config.project_revision),
                 static_cast<unsigned long>(counters.rt_frames),
                 static_cast<unsigned long>(counters.groups_applied),
                 static_cast<unsigned long>(counters.project_beacons),
                 static_cast<unsigned long>(counters.status_beacons),
                 static_cast<unsigned long>(counters.dropped_unbound),
                 static_cast<unsigned long>(counters.dropped_not_hub),
                 static_cast<unsigned long>(counters.dropped_out_of_order),
                 static_cast<unsigned long>(session.rejected_total()),
                 static_cast<unsigned long>(session.rejected_for(radio_session::RejectReason::BAD_TAG)),
                 static_cast<unsigned long>(session.rejected_for(radio_session::RejectReason::REPLAY)),
                 static_cast<unsigned long>(link.rx_frames),
                 static_cast<unsigned long>(link.rx_dropped_queue_full),
                 static_cast<long>(link.rssi_last), static_cast<unsigned long>(link.refused_sends),
                 product_stack::telemetry_subscribed() ? "subscribed" : "none");
    }
}

bool start_radio() {
    if (!g_config.provisioned) {
        ESP_LOGW(TAG, "not provisioned: the radio stays off. Provision this Bridge over USB "
                      "(fw_bridge/README.md)");
        return false;
    }
    if (!g_config.dictionary_parsed) {
        // Invariant 1: a dictionary this build cannot parse decodes nothing.
        ESP_LOGE(TAG, "the provisioned dictionary does not parse (%s): the radio stays off",
                 gauge_ui::parse_status_name(g_config.parse_status));
        return false;
    }

    // Wi-Fi keeps its calibration data in NVS. The Bridge keeps nothing else there - it has no
    // epoch, because it protects nothing - so a partition that cannot be read is erased.
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "nvs: %s, erasing the nvs partition (prov_* untouched)", esp_err_to_name(nvs));
        nvs_flash_erase();
        nvs = nvs_flash_init();
    }
    if (nvs != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init: %s; the radio stays off", esp_err_to_name(nvs));
        return false;
    }

    link_espnow::Config link_config;
    link_config.channel = g_config.channel;
    // D-080: received frames queue by plane, RT and beacons latest wins, ctl first in first out.
    link_config.lanes = radio_session::RECEIVE_LANES;
    link_config.lane_count = radio_session::RECEIVE_LANE_COUNT;
    link_config.classifier = &radio_session::lane_for;
    const esp_err_t link = g_link.start(link_config);
    if (link != ESP_OK) {
        ESP_LOGE(TAG, "ESP-NOW: %s; the radio stays off", esp_err_to_name(link));
        return false;
    }
    if (!g_session.configure(g_config.session)) {
        ESP_LOGE(TAG, "radio session refused its configuration");
        return false;
    }
    g_session.set_receiver(&g_receiver);
    // configure() installed the session's own handler; this one takes the lock first.
    g_link.set_receive_handler(&locked_receive, nullptr);
    g_radio_running = true;

    if (xTaskCreate(telemetry_task, "bridge_tlm", TELEMETRY_STACK_BYTES, nullptr,
                    TELEMETRY_PRIORITY, nullptr) != pdPASS ||
        xTaskCreate(status_task, "bridge_status", STATUS_STACK_BYTES, nullptr, STATUS_PRIORITY,
                    nullptr) != pdPASS) {
        ESP_LOGE(TAG, "could not start the telemetry and status tasks");
        return false;
    }
    ESP_LOGI(TAG, "listening on channel %u for the Hub's RT, project revision %lu; dictionary %s",
             g_config.channel, static_cast<unsigned long>(g_config.project_revision),
             g_dictionary.name());
    return true;
}

}  // namespace

extern "C" void app_main(void) {
    ESP_LOGI(TAG, "OBDuck Bridge - receive-only: the Hub's RT to the Console over USB, no radio "
                  "transmit path");
    g_lock = xSemaphoreCreateMutexStatic(&g_lock_storage);

    // The product stack first: it loads the active configuration and hands it to
    // on_configuration() before its task can take a commit.
    product_stack::Config product;
    product.device_kind = usb_protocol::DEVICE_ROLE_BRIDGE;
    product.bundle_role = obduck_ctl_DeviceRole_DEVICE_ROLE_BRIDGE;
    product.hardware = HARDWARE_STRING;
    product.task_name = "bridge_product";
    product.on_configuration = &on_configuration;
    product.status_source = &g_status;
#if CONFIG_OBDUCK_BRIDGE_USB_LOG
    product.output = &g_discard;
#else
    product.output = &obduck_bridge::usb::product_output();
#endif
    if (!product_stack::start(product)) {
        ESP_LOGE(TAG, "product protocol did not start");
    }
    if (!obduck_bridge::usb::start(&product_stack::received, &product_stack::line_state)) {
        ESP_LOGE(TAG, "USB did not start; no Console product interface");
    }

    start_radio();
}
