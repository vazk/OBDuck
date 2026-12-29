#include "obduck/link_espnow/link_espnow.hpp"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"

#include <cstring>

namespace obduck {
namespace link_espnow {

namespace {

const char* TAG = "link_espnow";

// ESP-NOW's callbacks have no context argument, so the one instance is found here.
EspNowLink* g_instance = nullptr;

link::Status status_from_send_error(esp_err_t err) {
    switch (err) {
        case ESP_OK:
            return link::Status::OK;
        case ESP_ERR_ESPNOW_NOT_INIT:
            return link::Status::NOT_STARTED;
        case ESP_ERR_ESPNOW_NO_MEM:
            return link::Status::QUEUE_FULL;
        case ESP_ERR_ESPNOW_NOT_FOUND:
            return link::Status::UNKNOWN_PEER;
        default:
            return link::Status::INVALID_ARGUMENT;
    }
}

}  // namespace

esp_err_t EspNowLink::start(const Config& config) {
    if (started_ || g_instance != nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (config.channel < 1 || config.channel > 13) {
        return ESP_ERR_INVALID_ARG;
    }

    // The lanes are set before the radio can call back into them (D-080).
    if (config.lanes != nullptr &&
        !lanes_.configure(config.lanes, config.lane_count, config.classifier)) {
        return ESP_ERR_INVALID_ARG;
    }
    own_delivery_task_ = config.own_delivery_task;
    g_instance = this;

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    const wifi_init_config_t wifi_config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wifi_config);
    if (err != ESP_OK) {
        return err;
    }
    // Station mode with no association, configuration in RAM, power save off.
    if ((err = esp_wifi_set_storage(WIFI_STORAGE_RAM)) != ESP_OK ||
        (err = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK ||
        (err = esp_wifi_set_ps(WIFI_PS_NONE)) != ESP_OK || (err = esp_wifi_start()) != ESP_OK ||
        (err = esp_wifi_set_channel(config.channel, WIFI_SECOND_CHAN_NONE)) != ESP_OK) {
        return err;
    }
    channel_ = config.channel;

    if ((err = esp_wifi_get_mac(WIFI_IF_STA, address_.data())) != ESP_OK) {
        return err;
    }

    if ((err = esp_now_init()) != ESP_OK ||
        (err = esp_now_register_recv_cb(&EspNowLink::on_receive)) != ESP_OK ||
        (err = esp_now_register_send_cb(&EspNowLink::on_send_done)) != ESP_OK) {
        return err;
    }
    // D-076: explicitly, every time, so ESP-IDF's default is never what decides.
    if ((err = esp_now_set_pmk(config.pmk.data())) != ESP_OK) {
        return err;
    }

    esp_now_peer_info_t broadcast = {};
    std::memcpy(broadcast.peer_addr, link::ADDRESS_BROADCAST.data(), ESP_NOW_ETH_ALEN);
    broadcast.channel = 0;
    broadcast.ifidx = WIFI_IF_STA;
    broadcast.encrypt = false;
    if ((err = esp_now_add_peer(&broadcast)) != ESP_OK) {
        return err;
    }

    if (own_delivery_task_) {
        // Allocated here, once, from internal RAM: a link with no delivery task of its own
        // (the radio runner's) reserves no stack for one.
        if (xTaskCreatePinnedToCore(&EspNowLink::delivery_task, "link_espnow",
                                    RX_TASK_STACK_BYTES / sizeof(StackType_t), this,
                                    config.rx_task_priority, &rx_task_,
                                    config.rx_task_core) != pdPASS) {
            rx_task_ = nullptr;
            return ESP_ERR_NO_MEM;
        }
        notify_task_ = rx_task_;
    }

    started_ = true;
    ESP_LOGI(TAG, "up on channel %u, mac %02x:%02x:%02x:%02x:%02x:%02x", channel_, address_[0],
             address_[1], address_[2], address_[3], address_[4], address_[5]);
    return ESP_OK;
}

const link::Address& EspNowLink::local_address() const {
    return address_;
}

link::Status EspNowLink::send(const link::Address& destination, const uint8_t* payload,
                              std::size_t length) {
    if (!started_) {
        return link::Status::NOT_STARTED;
    }
    if (payload == nullptr || length == 0) {
        return link::Status::INVALID_ARGUMENT;
    }
    // ESP-NOW v1's ceiling even where both ends speak v2 (PROTOCOL-BENCH.md).
    if (length > link::LINK_MAX_PAYLOAD_BYTES) {
        return link::Status::PAYLOAD_TOO_LARGE;
    }
    if (!link::is_broadcast(destination) && !esp_now_is_peer_exist(destination.data())) {
        return link::Status::UNKNOWN_PEER;
    }

    taskENTER_CRITICAL(&in_flight_lock_);
    in_flight_ = in_flight_ + 1;
    taskEXIT_CRITICAL(&in_flight_lock_);
    const esp_err_t err = esp_now_send(destination.data(), payload, length);
    if (err != ESP_OK) {
        // Refused, so no callback will come for it.
        taskENTER_CRITICAL(&in_flight_lock_);
        if (in_flight_ > 0) {
            in_flight_ = in_flight_ - 1;
        }
        taskEXIT_CRITICAL(&in_flight_lock_);
        stats_.tx_refused = stats_.tx_refused + 1;
        if (err == ESP_ERR_ESPNOW_NO_MEM) {
            stats_.tx_no_mem = stats_.tx_no_mem + 1;
        }
        return status_from_send_error(err);
    }
    stats_.tx_accepted = stats_.tx_accepted + 1;
    return link::Status::OK;
}

uint32_t EspNowLink::frames_in_flight() const {
    taskENTER_CRITICAL(&in_flight_lock_);
    const uint32_t count = in_flight_;
    taskEXIT_CRITICAL(&in_flight_lock_);
    return count;
}

void EspNowLink::forget_frame_in_flight() {
    taskENTER_CRITICAL(&in_flight_lock_);
    if (in_flight_ > 0) {
        in_flight_ = in_flight_ - 1;
    }
    taskEXIT_CRITICAL(&in_flight_lock_);
    stats_.tx_in_flight_forgotten = stats_.tx_in_flight_forgotten + 1;
}

void EspNowLink::set_receive_handler(link::ReceiveHandler handler, void* context) {
    // Two words, written from the configuring task while the delivery task may be reading
    // them. Context first, so a handler is never seen with a stale context.
    handler_context_ = context;
    handler_ = handler;
}

esp_err_t EspNowLink::add_peer(const link::Address& mac, const uint8_t* lmk) {
    if (!started_) {
        return ESP_ERR_INVALID_STATE;
    }
    if (link::is_broadcast(mac)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_now_peer_info_t peer = {};
    std::memcpy(peer.peer_addr, mac.data(), ESP_NOW_ETH_ALEN);
    peer.channel = 0;
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = (lmk != nullptr);
    if (lmk != nullptr) {
        std::memcpy(peer.lmk, lmk, ESP_NOW_KEY_LEN);
    }
    const esp_err_t err = esp_now_add_peer(&peer);
    std::memset(peer.lmk, 0, sizeof(peer.lmk));
    return err;
}

esp_err_t EspNowLink::remove_peer(const link::Address& mac) {
    if (!started_) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_now_del_peer(mac.data());
}

esp_err_t EspNowLink::set_pmk(const std::array<uint8_t, 16>& pmk) {
    if (!started_) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_now_set_pmk(pmk.data());
}

esp_err_t EspNowLink::set_channel(uint8_t channel) {
    if (!started_) {
        return ESP_ERR_INVALID_STATE;
    }
    if (channel < 1 || channel > 13) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t err = esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    if (err == ESP_OK) {
        channel_ = channel;
    }
    return err;
}

Stats EspNowLink::stats() const {
    return stats_;
}

void EspNowLink::reset_stats() {
    stats_ = Stats();
}

uint32_t EspNowLink::rx_task_stack_high_water_bytes() const {
    if (rx_task_ == nullptr) {
        return 0;
    }
    return static_cast<uint32_t>(uxTaskGetStackHighWaterMark(rx_task_)) * sizeof(StackType_t);
}

void EspNowLink::on_receive(const esp_now_recv_info_t* info, const uint8_t* data, int length) {
    EspNowLink* self = g_instance;
    if (self == nullptr || info == nullptr || data == nullptr || length <= 0) {
        return;
    }
    // Taken first, so the timestamp is as close to the air as this layer can get.
    const int64_t now = esp_timer_get_time();
    Stats& stats = self->stats_;
    stats.rx_frames = stats.rx_frames + 1;

    if (static_cast<std::size_t>(length) > link::LINK_MAX_PAYLOAD_BYTES) {
        // A v2 sender can transmit more than v1's ceiling; nothing in this system does.
        stats.rx_dropped_oversized = stats.rx_dropped_oversized + 1;
        return;
    }

    link::Received item;
    std::memcpy(item.frame.source.data(), info->src_addr, ESP_NOW_ETH_ALEN);
    if (info->des_addr != nullptr) {
        std::memcpy(item.frame.destination.data(), info->des_addr, ESP_NOW_ETH_ALEN);
    }
    item.frame.length = static_cast<std::size_t>(length);
    std::memcpy(item.frame.payload.data(), data, item.frame.length);
    item.arrival_us = now;
    if (info->rx_ctrl != nullptr) {
        item.rssi = info->rx_ctrl->rssi;
        item.noise_floor = info->rx_ctrl->noise_floor;
    }

    if (stats.rssi_count == 0 || item.rssi < stats.rssi_min) {
        stats.rssi_min = item.rssi;
    }
    if (stats.rssi_count == 0 || item.rssi > stats.rssi_max) {
        stats.rssi_max = item.rssi;
    }
    stats.rssi_last = item.rssi;
    stats.rssi_sum = stats.rssi_sum + item.rssi;
    stats.rssi_count = stats.rssi_count + 1;
    stats.noise_floor_last = item.noise_floor;

    // Never block the Wi-Fi task. A full lane loses a frame and says so (D-080).
    taskENTER_CRITICAL(&self->lanes_lock_);
    const link::FileResult filed = self->lanes_.file(item);
    taskEXIT_CRITICAL(&self->lanes_lock_);
    if (filed == link::FileResult::UNCLASSIFIED) {
        stats.rx_unclassified = stats.rx_unclassified + 1;
        return;
    }
    if (filed == link::FileResult::REFUSED_FULL ||
        filed == link::FileResult::QUEUED_DROPPING_OLDEST) {
        stats.rx_dropped_queue_full = stats.rx_dropped_queue_full + 1;
    }
    TaskHandle_t const task = self->notify_task_;
    if (task != nullptr && filed != link::FileResult::REFUSED_FULL) {
        xTaskNotifyGive(task);
    }
}

bool EspNowLink::take(link::Received& out) {
    taskENTER_CRITICAL(&lanes_lock_);
    const bool taken = lanes_.take(out);
    taskEXIT_CRITICAL(&lanes_lock_);
    if (taken) {
        stats_.rx_delivered = stats_.rx_delivered + 1;
    }
    return taken;
}

link::LaneQueueStats EspNowLink::lane_stats() const {
    taskENTER_CRITICAL(&lanes_lock_);
    const link::LaneQueueStats copy = lanes_.stats();
    taskEXIT_CRITICAL(&lanes_lock_);
    return copy;
}

void EspNowLink::on_send_done(const esp_now_send_info_t* info, esp_now_send_status_t status) {
    (void)info;
    EspNowLink* self = g_instance;
    if (self == nullptr) {
        return;
    }
    if (status == ESP_NOW_SEND_SUCCESS) {
        self->stats_.tx_done_ok = self->stats_.tx_done_ok + 1;
    } else {
        self->stats_.tx_done_fail = self->stats_.tx_done_fail + 1;
    }
    // Either way the frame has left the driver: the next may go (D-109). A callback for a
    // frame the layer above already forgot finds nothing to count down.
    taskENTER_CRITICAL(&self->in_flight_lock_);
    if (self->in_flight_ > 0) {
        self->in_flight_ = self->in_flight_ - 1;
    }
    taskEXIT_CRITICAL(&self->in_flight_lock_);
    // The radio runner's task, when it takes the frames, sends that next frame now rather than
    // at its next tick. A delivery task of this link's own has nothing to send.
    TaskHandle_t const task = self->notify_task_;
    if (!self->own_delivery_task_ && task != nullptr) {
        xTaskNotifyGive(task);
    }
}

void EspNowLink::delivery_task(void* argument) {
    static_cast<EspNowLink*>(argument)->deliver_forever();
}

void EspNowLink::deliver_forever() {
    // One item, reused: the lanes copy out into it, and nothing here allocates.
    static link::Received item;
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (take(item)) {
            current_rssi_ = item.rssi;
            current_rx_time_us_ = item.arrival_us;
            const link::ReceiveHandler handler = handler_;
            void* const context = handler_context_;
            if (handler != nullptr) {
                handler(context, item.frame);
            }
        }
    }
}

}  // namespace link_espnow
}  // namespace obduck
