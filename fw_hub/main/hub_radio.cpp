#include "hub_radio.hpp"

#include "obduck/epoch_store/epoch_store.hpp"
#include "obduck/epoch_store_nvs/nvs_epoch_cell.hpp"
#include "obduck/link_espnow/link_espnow.hpp"
#include "obduck/product_stack/topic_plan.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include <atomic>
#include <cstring>

namespace obduck_hub {
namespace radio {
namespace {

using namespace obduck;

const char* TAG = "hub_radio";

// The epoch lives in NVS in a namespace of its own (epoch_store_nvs). The protocol bench
// uses another, so a board moved between the two never shares a sequence.
constexpr const char* NVS_NAMESPACE = "obduck_hub";
constexpr const char* NVS_EPOCH_KEY = "rt_epoch";

// The publisher's step. The fastest declared group is 50 Hz, so a group is at most this late
// when it is sent, and its age says so.
constexpr uint64_t TICK_US = 5000;
constexpr uint32_t TASK_STACK_BYTES = 6144;
constexpr UBaseType_t TASK_PRIORITY = 5;

enum class State : uint8_t {
    NOT_PROVISIONED = 0,
    PLAN_REFUSED = 1,
    NVS_FAILED = 2,
    EPOCH_FAILED = 3,
    RADIO_FAILED = 4,
    PUBLISHING = 5
};

const char* state_name(State state) {
    switch (state) {
        case State::NOT_PROVISIONED: return "not provisioned, radio off";
        case State::PLAN_REFUSED: return "dictionary gives nothing to publish, radio off";
        case State::NVS_FAILED: return "NVS unavailable, radio off";
        case State::EPOCH_FAILED: return "epoch not persisted, radio off";
        case State::RADIO_FAILED: return "ESP-NOW did not start, radio off";
        case State::PUBLISHING: return "publishing";
    }
    return "unknown";
}

// Copied at boot from the active bundle; see product_stack::BootConfiguration.
struct Copied {
    bool provisioned = false;
    product_stack::PlanStatus plan_status = product_stack::PlanStatus::NOT_CANONICAL;
    rt_publisher::TopicPlan plan;
    radio_session::SessionConfig session;
    rt_publisher::HubIdentity identity;
    uint8_t channel = 0;
};

Copied g_config;
std::atomic<State> g_state{State::NOT_PROVISIONED};

link_espnow::EspNowLink g_link;
epoch_store_nvs::NvsEpochCell g_cell;
epoch_store::CellEpochStore g_epochs(g_cell);
wire::NonceSequencer g_sequencer;
radio_session::RadioSession g_session(g_link, g_sequencer);
rt_publisher::SimulatedTopic g_source;
rt_publisher::HubPublisher g_publisher(g_session, g_source);

TaskHandle_t g_task = nullptr;
esp_timer_handle_t g_timer = nullptr;

class LiveStatus final : public usb_protocol::StatusSource {
public:
    usb_protocol::LiveStatus live_status() const override {
        usb_protocol::LiveStatus live;
        const State state = g_state.load();
        // Publishing and not stopped by the Console's SetStreaming (D-049).
        live.streaming = state == State::PUBLISHING && g_publisher.streaming();
        live.configuration_fault = state == State::PLAN_REFUSED;
        live.uptime_us = static_cast<uint64_t>(esp_timer_get_time());
        return live;
    }
};

LiveStatus g_status;

template <std::size_t N, typename BytesField>
void copy_field(std::array<uint8_t, N>& out, const BytesField& field) {
    out.fill(0);
    std::memcpy(out.data(), field.bytes, field.size < N ? field.size : N);
}

void timer_fired(void*) {
    xTaskNotifyGive(g_task);
}

void publisher_task(void*) {
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        g_publisher.tick(static_cast<uint64_t>(esp_timer_get_time()));
    }
}

rt_publisher::HoldSchedule configured_hold(const rt_publisher::TopicPlan& plan) {
    rt_publisher::HoldSchedule hold;
    if (CONFIG_OBDUCK_HUB_SIM_HOLD_S <= 0 || plan.group_count == 0) {
        return hold;
    }
    const int group = CONFIG_OBDUCK_HUB_SIM_HOLD_GROUP < 0
                          ? static_cast<int>(plan.group_count) - 1
                          : CONFIG_OBDUCK_HUB_SIM_HOLD_GROUP;
    if (group >= static_cast<int>(plan.group_count)) {
        ESP_LOGW(TAG, "simulated hold names group %d; the dictionary declares %u: no hold", group,
                 static_cast<unsigned>(plan.group_count));
        return hold;
    }
    hold.enabled = true;
    hold.group = static_cast<uint8_t>(group);
    hold.period_ms = static_cast<uint32_t>(CONFIG_OBDUCK_HUB_SIM_HOLD_PERIOD_S) * 1000u;
    hold.hold_ms = static_cast<uint32_t>(CONFIG_OBDUCK_HUB_SIM_HOLD_S) * 1000u;
    return hold;
}

}  // namespace

void on_configuration(const product_stack::BootConfiguration& configuration, void* context) {
    (void)context;
    g_config = Copied();
    const provisioning::Bundle* bundle = configuration.bundle;
    if (bundle == nullptr || configuration.state == nullptr) {
        return;
    }
    const usb_protocol::DeviceState& state = *configuration.state;
    g_config.provisioned = true;
    g_config.channel = static_cast<uint8_t>(bundle->espnow_channel);

    g_config.session.own_address = rt_publisher::HUB_ADDRESS;
    copy_field(g_config.session.project_id, bundle->project_id);
    copy_field(g_config.session.own_device_id, bundle->device_id);
    copy_field(g_config.session.broadcast_key, bundle->broadcast_key);

    g_config.identity.project_id = g_config.session.project_id;
    g_config.identity.hub_device_id = g_config.session.own_device_id;
    g_config.identity.project_revision = bundle->project_revision;
    g_config.identity.espnow_channel = g_config.channel;
    std::memcpy(g_config.identity.dictionary_sha256.data(), state.dictionary_sha256.data(),
                state.dictionary_sha256.length() < 32 ? state.dictionary_sha256.length() : 32);
    std::memcpy(g_config.identity.boot_nonce.data(), state.boot_nonce.data(),
                state.boot_nonce.length() < 16 ? state.boot_nonce.length() : 16);

    g_config.plan_status = product_stack::topic_plan_from_dictionary(
        bundle->signal_dictionary.bytes, bundle->signal_dictionary.size, g_config.plan);
}

bool start() {
    if (!g_config.provisioned) {
        g_state.store(State::NOT_PROVISIONED);
        ESP_LOGW(TAG, "not provisioned: the radio stays off and nothing is transmitted. "
                      "Provision this Hub over its product interface (fw_hub/README.md)");
        return false;
    }
    if (g_config.plan_status != product_stack::PlanStatus::OK) {
        g_state.store(State::PLAN_REFUSED);
        ESP_LOGE(TAG, "the provisioned dictionary gives no RT plan (%s): nothing is transmitted",
                 product_stack::plan_status_name(g_config.plan_status));
        return false;
    }

    // NVS holds the epoch and Wi-Fi's calibration data. It is never erased here: erasing it
    // would restart the epoch and repeat nonces under the provisioned key (D-045).
    const esp_err_t nvs = nvs_flash_init();
    if (nvs != ESP_OK) {
        g_state.store(State::NVS_FAILED);
        ESP_LOGE(TAG, "nvs_flash_init: %s; not erasing it, nothing is transmitted",
                 esp_err_to_name(nvs));
        return false;
    }
    const esp_err_t cell = g_cell.open(NVS_NAMESPACE, NVS_EPOCH_KEY);
    const wire::SequencerStatus sequencer =
        cell == ESP_OK ? g_sequencer.begin_boot(g_epochs) : wire::SequencerStatus::LOAD_FAILED;
    if (sequencer != wire::SequencerStatus::OK) {
        g_state.store(State::EPOCH_FAILED);
        ESP_LOGE(TAG, "epoch: %s (nvs %s); nothing is transmitted",
                 wire::sequencer_status_name(sequencer), esp_err_to_name(cell));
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
        g_state.store(State::RADIO_FAILED);
        ESP_LOGE(TAG, "ESP-NOW: %s; nothing is transmitted", esp_err_to_name(link));
        return false;
    }
    if (!g_session.configure(g_config.session)) {
        g_state.store(State::RADIO_FAILED);
        ESP_LOGE(TAG, "radio session refused its configuration");
        return false;
    }

    g_source.attach(g_config.plan);
    g_source.set_hold(configured_hold(g_config.plan));
    if (!g_publisher.start(g_config.identity, static_cast<uint64_t>(esp_timer_get_time() / 1000))) {
        g_state.store(State::PLAN_REFUSED);
        return false;
    }

    if (xTaskCreate(publisher_task, "hub_rt", TASK_STACK_BYTES, nullptr, TASK_PRIORITY, &g_task) !=
        pdPASS) {
        g_state.store(State::RADIO_FAILED);
        ESP_LOGE(TAG, "could not start the publisher task");
        return false;
    }
    esp_timer_create_args_t timer = {};
    timer.callback = &timer_fired;
    timer.name = "hub_rt";
    if (esp_timer_create(&timer, &g_timer) != ESP_OK ||
        esp_timer_start_periodic(g_timer, TICK_US) != ESP_OK) {
        g_state.store(State::RADIO_FAILED);
        ESP_LOGE(TAG, "could not start the publisher timer");
        return false;
    }

    g_state.store(State::PUBLISHING);
    const rt_publisher::HoldSchedule& hold = g_source.hold();
    ESP_LOGI(TAG, "publishing RT on channel %u, epoch %u, topic %u, %u groups, project revision %lu",
             g_config.channel, g_sequencer.epoch(), g_config.plan.topic_id,
             static_cast<unsigned>(g_config.plan.group_count),
             static_cast<unsigned long>(g_config.identity.project_revision));
    if (hold.enabled) {
        ESP_LOGI(TAG, "simulated source holds group %u for %lu s of every %lu s", hold.group,
                 static_cast<unsigned long>(hold.hold_ms / 1000u),
                 static_cast<unsigned long>(hold.period_ms / 1000u));
    }
    return true;
}

const usb_protocol::StatusSource& status_source() {
    return g_status;
}

rt_publisher::HubPublisher& publisher() {
    return g_publisher;
}

void log_status() {
    const State state = g_state.load();
    if (state != State::PUBLISHING) {
        ESP_LOGI(TAG, "radio: %s", state_name(state));
        return;
    }
    const rt_publisher::PublisherCounters& counters = g_publisher.counters();
    ESP_LOGI(TAG, "radio: publishing, rt %lu frames %lu groups, beacons %lu/%lu, send failures %lu (%s)",
             static_cast<unsigned long>(counters.rt_frames),
             static_cast<unsigned long>(counters.rt_groups),
             static_cast<unsigned long>(counters.project_beacons),
             static_cast<unsigned long>(counters.status_beacons),
             static_cast<unsigned long>(counters.send_failures),
             radio_session::send_status_name(counters.last_failure));
}

}  // namespace radio
}  // namespace obduck_hub
