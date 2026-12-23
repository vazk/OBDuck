#pragma once

// DEVICE ONLY. A `link::Link` over ESP-IDF's `esp_now` API that receives and cannot transmit.
//
// The receive-only Bridge (D-069) transmits nothing on the radio. Refusing in software would
// leave a send path in the image for a later change to reach; this link has none. Its send()
// refuses every frame and counts the attempt, it never calls esp_now_send(), and it lives in
// its own translation unit, so an image that uses it and not EspNowLink does not contain
// esp_now_send at all. tools/ci/build_firmware.sh checks fw_bridge's ELF for that symbol.
//
// The radio arrangement is EspNowLink's (link_espnow.hpp), minus everything for sending:
// station mode with no association and no scan, so the station itself sends nothing; one
// fixed channel; power save off, because RT is a broadcast that is never retransmitted; the
// configuration in RAM. No peer is added: ESP-NOW delivers broadcast frames without one.
//
// The receive callback files the frame into a receive lane (D-080) and a task this layer owns
// hands it on, exactly as EspNowLink does with its own delivery task. ESP-NOW's callbacks carry no context, so an image starts
// one ESP-NOW link of either kind, never both.

#include "obduck/link/link.hpp"
#include "obduck/link_espnow/link_espnow.hpp"

#include "esp_err.h"
#include "esp_now.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace link_espnow {

struct ReceiveStats {
    uint32_t rx_frames = 0;
    uint32_t rx_delivered = 0;
    // Frames a full lane lost (D-080).
    uint32_t rx_dropped_queue_full = 0;
    // Frames the classifier placed in no lane: not this system's.
    uint32_t rx_unclassified = 0;
    uint32_t rx_dropped_oversized = 0;
    // send() calls, every one refused. Nonzero is a defect in the layer above.
    uint32_t refused_sends = 0;
    int32_t rssi_last = 0;
};

class EspNowReceiveLink final : public link::Link {
public:
    EspNowReceiveLink() = default;
    ~EspNowReceiveLink() override = default;

    // Brings up Wi-Fi and ESP-NOW for receiving and starts the delivery task. Call once,
    // after nvs_flash_init(). It sets Config::pmk as every device does (D-076), although
    // nothing here is encrypted by ESP-NOW and nothing is sent.
    esp_err_t start(const Config& config);

    bool is_started() const {
        return started_;
    }

    const link::Address& local_address() const override;

    // Refuses: this link has no transmit path.
    link::Status send(const link::Address& destination, const uint8_t* payload,
                      std::size_t length) override;

    void set_receive_handler(link::ReceiveHandler handler, void* context) override;

    uint8_t channel() const {
        return channel_;
    }

    ReceiveStats stats() const;

private:
    static void on_receive(const esp_now_recv_info_t* info, const uint8_t* data, int length);
    static void delivery_task(void* argument);
    void deliver_forever();

    bool started_ = false;
    uint8_t channel_ = 0;
    link::Address address_ = {};
    link::ReceiveHandler handler_ = nullptr;
    void* handler_context_ = nullptr;
    ReceiveStats stats_;

    // Filed by the Wi-Fi task, taken by the delivery task: one short critical section each.
    link::LaneQueues lanes_;
    portMUX_TYPE lanes_lock_ = portMUX_INITIALIZER_UNLOCKED;

    TaskHandle_t rx_task_ = nullptr;
    StaticTask_t rx_task_control_ = {};
    StackType_t rx_task_stack_[RX_TASK_STACK_BYTES / sizeof(StackType_t)] = {};
};

}  // namespace link_espnow
}  // namespace obduck
