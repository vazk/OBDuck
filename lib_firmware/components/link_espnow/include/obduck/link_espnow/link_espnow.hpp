#pragma once

// DEVICE ONLY. `link::Link` over ESP-IDF's own `esp_now` API (D-073).
//
// This is the only layer in the firmware that knows ESP-NOW exists (invariant 9). It moves
// opaque bytes between MAC addresses and reports what the radio said about them; it does not
// parse a payload, choose a key, or retransmit anything.
//
// The radio arrangement, and why:
//
//   - Wi-Fi in station mode with no association. ESP-NOW needs the Wi-Fi driver running,
//     and an association would let an access point move the channel.
//   - One fixed channel, set here. Every device in a project is on the channel its bundle
//     names (D-068); the protocol bench uses channel 6.
//   - Power save off. Modem sleep would make the radio miss broadcasts between wake windows,
//     and RT is a broadcast that is never retransmitted (invariant 3).
//   - Configuration kept in RAM, so this layer writes nothing to the NVS partition.
//   - The broadcast peer is added at start. Unicast peers are added explicitly, each with an
//     optional native LMK. The primary master key that native LMK encryption uses is set
//     explicitly at every start, to the public constant ESPNOW_PMK (D-076), so two builds
//     agree whatever ESP-IDF's own default is.
//   - The send callback runs in the Wi-Fi task too. It counts the frame done, so the layer
//     above sees frames_in_flight() fall and sends its next ctl frame only then (D-109), and
//     it wakes the radio runner's task, when there is one, so that next frame need not wait
//     for the runner's tick.
//   - The receive callback runs in the Wi-Fi task. It files the frame into a receive lane
//     (D-080) and returns. Either a task this layer owns delivers it to the handler, or the
//     radio runner's task takes it with take(). The delivery task, when there is one, is
//     created in start(), stack included, so an image without it reserves none of its RAM.
//     Nothing is allocated after start(). A full lane loses a frame and counts it: RT is
//     lossy by design, and blocking the Wi-Fi task would lose more. Which lane a frame goes in is the layer above's to say, through
//     Config::classifier, because this layer does not parse a payload.
//
// ESP-NOW's callbacks carry no context pointer, so there is one EspNowLink per image.

#include "obduck/link/lane_queues.hpp"
#include "obduck/link/link.hpp"

#include "esp_err.h"
#include "esp_now.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace link_espnow {

constexpr uint32_t RX_TASK_STACK_BYTES = 6144;

// D-076 and docs/14-wire-format.md § MVP/V1 private-fleet pairwise key separation: the
// ESP-NOW primary master key is the 16 bytes of ASCII "OBDuck-PMK-v1" and three zero bytes,
// hex 4f424475636b2d504d4b2d7631000000. It is public on purpose. Native encryption's secrecy
// rests on the per-edge LMK, and no frame is ever authenticated by native encryption alone.
constexpr std::array<uint8_t, 16> ESPNOW_PMK = {{'O', 'B', 'D', 'u', 'c', 'k', '-', 'P', 'M',
                                                 'K', '-', 'v', '1', 0x00, 0x00, 0x00}};

struct Config {
    // 1 to 13. The bench uses 6.
    uint8_t channel = 6;

    // The ESP-NOW primary master key, with which ESP-NOW protects each LMK. Always set at
    // start. Anything but ESPNOW_PMK is test equipment's: the protocol bench sets another
    // value to record what a mismatched PMK does (D-079).
    std::array<uint8_t, 16> pmk = ESPNOW_PMK;

    // D-080: the receive lanes, and the classifier that files a frame into one. Both come
    // from the layer above (radio_session::RECEIVE_LANES and lane_for). Left empty, one FIFO
    // lane of 16 that refuses the newest frame when full.
    const link::LaneSpec* lanes = nullptr;
    std::size_t lane_count = 0;
    link::Classifier classifier = nullptr;

    // True: a task this link owns hands each frame to the receive handler. False: the radio
    // runner's task takes frames with take() and is woken through set_receive_notify().
    // EspNowReceiveLink always delivers through its own task.
    bool own_delivery_task = true;

    // The delivery task: it runs the receive handler, so the handler's work happens here.
    UBaseType_t rx_task_priority = 10;
    BaseType_t rx_task_core = 0;
};

// What the radio reported. Read from other tasks for statistics; each field is one word.
struct Stats {
    // esp_now_send() accepted the frame.
    uint32_t tx_accepted = 0;
    // esp_now_send() refused it; tx_no_mem counts the refusals because its queue was full.
    uint32_t tx_refused = 0;
    uint32_t tx_no_mem = 0;
    // The send callback. For a unicast frame, failure means no MAC-layer acknowledgement.
    uint32_t tx_done_ok = 0;
    uint32_t tx_done_fail = 0;
    // Frames the layer above stopped waiting for: their send callback had not come.
    uint32_t tx_in_flight_forgotten = 0;

    // Frames the radio handed up, and what became of them.
    uint32_t rx_frames = 0;
    uint32_t rx_delivered = 0;
    // Frames a full lane lost: refused by a first-in-first-out lane, or an older one dropped
    // by a latest-wins lane. Per lane in lane_stats().
    uint32_t rx_dropped_queue_full = 0;
    // Frames the classifier placed in no lane: not this system's.
    uint32_t rx_unclassified = 0;
    uint32_t rx_dropped_oversized = 0;

    int32_t rssi_last = 0;
    int32_t rssi_min = 0;
    int32_t rssi_max = 0;
    int64_t rssi_sum = 0;
    uint32_t rssi_count = 0;
    int32_t noise_floor_last = 0;
};

class EspNowLink final : public link::Link {
public:
    EspNowLink() = default;
    ~EspNowLink() override = default;

    // Brings up Wi-Fi and ESP-NOW and starts the delivery task. Call once, after
    // nvs_flash_init(), which the Wi-Fi driver needs for its calibration data.
    esp_err_t start(const Config& config);

    bool is_started() const {
        return started_;
    }

    const link::Address& local_address() const override;
    link::Status send(const link::Address& destination, const uint8_t* payload,
                      std::size_t length) override;
    void set_receive_handler(link::ReceiveHandler handler, void* context) override;

    // Frames esp_now_send() accepted whose send callback has not come yet.
    uint32_t frames_in_flight() const override;
    void forget_frame_in_flight() override;

    // A unicast peer. `lmk` is 16 bytes or nullptr for an unencrypted peer.
    esp_err_t add_peer(const link::Address& mac, const uint8_t* lmk);
    esp_err_t remove_peer(const link::Address& mac);

    // TEST EQUIPMENT ONLY. Replaces the primary master key start() set. The protocol bench
    // sets another value to record what a mismatched PMK does (D-079). Whether a peer added
    // before the change follows it is ESP-NOW's business, so a caller re-adds its peers after
    // calling this. Product firmware keeps ESPNOW_PMK from start().
    esp_err_t set_pmk(const std::array<uint8_t, 16>& pmk);

    // Moves the radio, and every peer with it, to another channel. For the channel
    // pre-screen; product firmware stays on its bundle's channel.
    esp_err_t set_channel(uint8_t channel);
    uint8_t channel() const {
        return channel_;
    }

    // Valid only inside the receive handler: what the radio reported about the frame being
    // delivered, and when the callback saw it, on the esp_timer clock.
    int32_t current_rx_rssi() const {
        return current_rssi_;
    }
    int64_t current_rx_time_us() const {
        return current_rx_time_us_;
    }

    Stats stats() const;
    void reset_stats();

    // The delivery task's least free stack since start, in bytes.
    uint32_t rx_task_stack_high_water_bytes() const;

    // Only without a delivery task (Config::own_delivery_task false): the received frame that
    // arrived first, across every lane. False when none waits.
    bool take(link::Received& out);

    // Only without a delivery task: the task to notify, with xTaskNotifyGive(), each time a
    // frame is filed.
    void set_receive_notify(TaskHandle_t task) {
        notify_task_ = task;
    }

    link::LaneQueueStats lane_stats() const;

private:
    static void on_receive(const esp_now_recv_info_t* info, const uint8_t* data, int length);
    static void on_send_done(const esp_now_send_info_t* info, esp_now_send_status_t status);
    static void delivery_task(void* argument);

    void deliver_forever();

    bool started_ = false;
    uint8_t channel_ = 0;
    link::Address address_ = {};
    link::ReceiveHandler handler_ = nullptr;
    void* handler_context_ = nullptr;

    volatile int32_t current_rssi_ = 0;
    volatile int64_t current_rx_time_us_ = 0;

    Stats stats_;

    // Filed by the Wi-Fi task, taken by the delivering task: one short critical section each.
    link::LaneQueues lanes_;
    mutable portMUX_TYPE lanes_lock_ = portMUX_INITIALIZER_UNLOCKED;
    TaskHandle_t volatile notify_task_ = nullptr;
    bool own_delivery_task_ = true;

    // Counted up before esp_now_send(), so a send callback that races ahead never finds it
    // zero, and down in the send callback. One short critical section each.
    uint32_t in_flight_ = 0;
    mutable portMUX_TYPE in_flight_lock_ = portMUX_INITIALIZER_UNLOCKED;

    // Only with Config::own_delivery_task: created once in start(), from internal RAM. Not a
    // member array, so a link the radio runner drives carries no unused stack.
    TaskHandle_t rx_task_ = nullptr;
};

}  // namespace link_espnow
}  // namespace obduck
