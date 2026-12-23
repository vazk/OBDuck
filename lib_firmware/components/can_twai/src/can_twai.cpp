#include "obduck/can_twai/can_twai.hpp"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"

namespace obduck {
namespace can_twai {

namespace {

const char* TAG = "can_twai";

}  // namespace

TwaiController::TwaiController(const Pins& pins, QueueHandle_t receive_queue)
    : pins_(pins), receive_queue_(receive_queue) {
    for (TxSlot& slot : tx_slots_) {
        slot.in_use.store(false);
    }
    park_tx_pin(pins_.tx_gpio);
}

TwaiController::~TwaiController() {
    stop();
}

void TwaiController::park_tx_pin(int tx_gpio) {
    if (tx_gpio < 0) {
        return;
    }
    const gpio_num_t pin = static_cast<gpio_num_t>(tx_gpio);
    // Level first, then direction: the output register already holds HIGH at the moment
    // the pin starts driving, so there is no low glitch on the way in.
    gpio_set_level(pin, 1);
    gpio_config_t config = {};
    config.pin_bit_mask = 1ULL << tx_gpio;
    config.mode = GPIO_MODE_OUTPUT;
    config.pull_up_en = GPIO_PULLUP_ENABLE;
    config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    config.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&config);
    gpio_set_level(pin, 1);
}

bool TwaiController::start(can::Bitrate bitrate, bool listen_only) {
    if (node_ != nullptr) {
        ESP_LOGE(TAG, "start while started; stop first");
        return false;
    }

    twai_onchip_node_config_t config = {};
    config.io_cfg.tx = listen_only ? GPIO_NUM_NC : static_cast<gpio_num_t>(pins_.tx_gpio);
    config.io_cfg.rx = static_cast<gpio_num_t>(pins_.rx_gpio);
    config.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    config.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    config.bit_timing.bitrate = can::bitrate_bits_per_second(bitrate);
    // A queue even in listen-only, where nothing is ever queued. The driver accepts depth 0
    // for a listen-only node and then creates no queue, but twai_node_get_info() calls
    // uxQueueSpacesAvailable() on it regardless, and FreeRTOS asserts on a NULL queue. Found
    // on the board: the first SLCAN `F` after `O` reset the Hub.
    config.tx_queue_depth = TX_QUEUE_DEPTH;
    // Hardware retry is bounded. A frame nobody acknowledges - the bench with no second
    // node - must fail, not retransmit forever onto the bus.
    config.fail_retry_cnt = 3;
    config.flags.enable_listen_only = listen_only ? 1 : 0;

    twai_node_handle_t node = nullptr;
    esp_err_t result = twai_new_node_onchip(&config, &node);
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "twai_new_node_onchip failed: %s", esp_err_to_name(result));
        park_tx_pin(pins_.tx_gpio);
        return false;
    }

    twai_event_callbacks_t callbacks = {};
    callbacks.on_rx_done = &TwaiController::on_rx_done;
    callbacks.on_tx_done = &TwaiController::on_tx_done;
    result = twai_node_register_event_callbacks(node, &callbacks, this);
    if (result == ESP_OK) {
        result = twai_node_enable(node);
    }
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "TWAI node setup failed: %s", esp_err_to_name(result));
        twai_node_delete(node);
        park_tx_pin(pins_.tx_gpio);
        return false;
    }

    node_ = node;
    ESP_LOGI(TAG, "started at %lu bit/s, %s", static_cast<unsigned long>(config.bit_timing.bitrate),
             listen_only ? "listen-only, TX pin not routed" : "TX routed");
    return true;
}

void TwaiController::stop() {
    if (node_ != nullptr) {
        twai_node_disable(node_);
        twai_node_delete(node_);
        node_ = nullptr;
        ESP_LOGI(TAG, "stopped");
    }
    release_all_tx_slots();
    park_tx_pin(pins_.tx_gpio);
}

can::ControllerTransmit TwaiController::transmit(const can::Frame& frame) {
    if (node_ == nullptr) {
        return can::ControllerTransmit::FAULT;
    }

    TxSlot* free_slot = nullptr;
    for (TxSlot& slot : tx_slots_) {
        bool expected = false;
        if (slot.in_use.compare_exchange_strong(expected, true)) {
            free_slot = &slot;
            break;
        }
    }
    if (free_slot == nullptr) {
        return can::ControllerTransmit::QUEUE_FULL;
    }

    free_slot->frame = twai_frame_t{};
    free_slot->frame.header.id = frame.id;
    free_slot->frame.header.ide = frame.extended ? 1 : 0;
    free_slot->frame.header.rtr = frame.remote ? 1 : 0;
    free_slot->frame.header.dlc = frame.dlc;
    for (std::size_t index = 0; index < frame.dlc; index = index + 1) {
        free_slot->data[index] = frame.data[index];
    }
    free_slot->frame.buffer = free_slot->data;
    // A remote frame carries a DLC and no data; the driver checks dlc against buffer_len
    // only when both are nonzero.
    free_slot->frame.buffer_len = frame.remote ? 0 : frame.dlc;

    const esp_err_t result = twai_node_transmit(node_, &free_slot->frame, 0);
    if (result == ESP_OK) {
        return can::ControllerTransmit::QUEUED;
    }
    free_slot->in_use.store(false);
    if (result == ESP_ERR_TIMEOUT) {
        return can::ControllerTransmit::QUEUE_FULL;
    }
    return can::ControllerTransmit::FAULT;
}

can::ControllerStatus TwaiController::status() const {
    can::ControllerStatus status;
    if (node_ == nullptr) {
        return status;
    }
    twai_node_status_t node_status = {};
    if (twai_node_get_info(node_, &node_status, nullptr) != ESP_OK) {
        return status;
    }
    status.error_warning = node_status.state == TWAI_ERROR_WARNING;
    status.error_passive = node_status.state == TWAI_ERROR_PASSIVE;
    status.bus_off = node_status.state == TWAI_ERROR_BUS_OFF;
    return status;
}

uint32_t TwaiController::take_dropped_count() {
    return dropped_count_.exchange(0);
}

bool TwaiController::on_rx_done(twai_node_handle_t handle, const twai_rx_done_event_data_t* event,
                                void* context) {
    (void)event;
    TwaiController* self = static_cast<TwaiController*>(context);

    uint8_t data[can::CAN_MAX_DATA_BYTES] = {};
    twai_frame_t received = {};
    received.buffer = data;
    received.buffer_len = sizeof(data);
    if (twai_node_receive_from_isr(handle, &received) != ESP_OK) {
        return false;
    }

    ReceivedFrame item;
    item.timestamp_ms = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    item.frame.id = received.header.id;
    item.frame.extended = received.header.ide != 0;
    item.frame.remote = received.header.rtr != 0;
    const uint8_t dlc = static_cast<uint8_t>(received.header.dlc);
    item.frame.dlc = dlc > can::CAN_MAX_DATA_BYTES ? can::CAN_MAX_DATA_BYTES : dlc;
    if (!item.frame.remote) {
        for (std::size_t index = 0; index < item.frame.dlc; index = index + 1) {
            item.frame.data[index] = data[index];
        }
    }

    BaseType_t higher_priority_woken = pdFALSE;
    if (xQueueSendFromISR(self->receive_queue_, &item, &higher_priority_woken) != pdTRUE) {
        self->dropped_count_.fetch_add(1);
    }
    return higher_priority_woken == pdTRUE;
}

bool TwaiController::on_tx_done(twai_node_handle_t handle, const twai_tx_done_event_data_t* event,
                                void* context) {
    (void)handle;
    TwaiController* self = static_cast<TwaiController*>(context);
    for (TxSlot& slot : self->tx_slots_) {
        if (&slot.frame == event->done_tx_frame) {
            slot.in_use.store(false);
            break;
        }
    }
    return false;
}

void TwaiController::release_all_tx_slots() {
    for (TxSlot& slot : tx_slots_) {
        slot.in_use.store(false);
    }
}

}  // namespace can_twai
}  // namespace obduck
