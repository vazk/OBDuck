// The receive-only ESP-NOW link. Deliberately its own translation unit, with no reference to
// esp_now_send(): see espnow_receive_link.hpp.
//
// The Wi-Fi bring-up is EspNowLink::start()'s, less the send callback and the broadcast peer.
// It is repeated rather than shared so that nothing this file links can reach a send.

#include "obduck/link_espnow/espnow_receive_link.hpp"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"

#include <cstring>

namespace obduck {
namespace link_espnow {

namespace {

const char* TAG = "espnow_rx";

EspNowReceiveLink* g_receive_instance = nullptr;

}  // namespace

esp_err_t EspNowReceiveLink::start(const Config& config) {
    if (started_ || g_receive_instance != nullptr) {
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
    g_receive_instance = this;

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
    // Station mode, never associated and never scanning, so the station sends nothing of its
    // own. Configuration in RAM; power save off so no broadcast is missed between wake windows.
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
        (err = esp_now_register_recv_cb(&EspNowReceiveLink::on_receive)) != ESP_OK ||
        (err = esp_now_set_pmk(config.pmk.data())) != ESP_OK) {
        return err;
    }

    rx_task_ = xTaskCreateStaticPinnedToCore(&EspNowReceiveLink::delivery_task, "espnow_rx",
                                             RX_TASK_STACK_BYTES / sizeof(StackType_t), this,
                                             config.rx_task_priority, rx_task_stack_,
                                             &rx_task_control_, config.rx_task_core);
    if (rx_task_ == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    started_ = true;
    ESP_LOGI(TAG, "receiving on channel %u, mac %02x:%02x:%02x:%02x:%02x:%02x; no transmit path",
             channel_, address_[0], address_[1], address_[2], address_[3], address_[4],
             address_[5]);
    return ESP_OK;
}

const link::Address& EspNowReceiveLink::local_address() const {
    return address_;
}

link::Status EspNowReceiveLink::send(const link::Address& destination, const uint8_t* payload,
                                     std::size_t length) {
    (void)destination;
    (void)payload;
    (void)length;
    stats_.refused_sends = stats_.refused_sends + 1;
    return link::Status::NOT_STARTED;
}

void EspNowReceiveLink::set_receive_handler(link::ReceiveHandler handler, void* context) {
    handler_context_ = context;
    handler_ = handler;
}

ReceiveStats EspNowReceiveLink::stats() const {
    return stats_;
}

void EspNowReceiveLink::on_receive(const esp_now_recv_info_t* info, const uint8_t* data,
                                   int length) {
    EspNowReceiveLink* self = g_receive_instance;
    if (self == nullptr || info == nullptr || data == nullptr || length <= 0) {
        return;
    }
    ReceiveStats& stats = self->stats_;
    stats.rx_frames = stats.rx_frames + 1;
    if (static_cast<std::size_t>(length) > link::LINK_MAX_PAYLOAD_BYTES) {
        stats.rx_dropped_oversized = stats.rx_dropped_oversized + 1;
        return;
    }

    link::Received item;
    item.arrival_us = esp_timer_get_time();
    std::memcpy(item.frame.source.data(), info->src_addr, ESP_NOW_ETH_ALEN);
    if (info->des_addr != nullptr) {
        std::memcpy(item.frame.destination.data(), info->des_addr, ESP_NOW_ETH_ALEN);
    }
    item.frame.length = static_cast<std::size_t>(length);
    std::memcpy(item.frame.payload.data(), data, item.frame.length);
    if (info->rx_ctrl != nullptr) {
        item.rssi = info->rx_ctrl->rssi;
    }
    stats.rssi_last = item.rssi;

    // Never block the Wi-Fi task. A full lane loses a frame and says so (D-080): RT is lossy.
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
    if (self->rx_task_ != nullptr && filed != link::FileResult::REFUSED_FULL) {
        xTaskNotifyGive(self->rx_task_);
    }
}

void EspNowReceiveLink::delivery_task(void* argument) {
    static_cast<EspNowReceiveLink*>(argument)->deliver_forever();
}

void EspNowReceiveLink::deliver_forever() {
    // One item, reused: the lanes copy out into it, and nothing here allocates.
    static link::Received item;
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (true) {
            taskENTER_CRITICAL(&lanes_lock_);
            const bool taken = lanes_.take(item);
            taskEXIT_CRITICAL(&lanes_lock_);
            if (!taken) {
                break;
            }
            const link::ReceiveHandler handler = handler_;
            void* const context = handler_context_;
            if (handler != nullptr) {
                handler(context, item.frame);
            }
            stats_.rx_delivered = stats_.rx_delivered + 1;
        }
    }
}

}  // namespace link_espnow
}  // namespace obduck
