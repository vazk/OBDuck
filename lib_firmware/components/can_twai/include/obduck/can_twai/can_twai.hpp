#pragma once

// `can::Controller` on the ESP32-S3's internal TWAI peripheral, through the ESP-IDF 5.5
// `esp_driver_twai` node API (docs/07-libraries.md).
//
// DEVICE ONLY. This is the hardware half of the seam `can::Bus` is written against; it has
// no host build and no host test, which is why it holds no policy. Every decision about
// whether to transmit is made in `can` and tested there. What this file owns is the part a
// laptop cannot check: pin routing, the driver's lifetime rules, and the receive interrupt.
//
// The TX pin, while the controller is listen-only or stopped:
//
//   The driver accepts a listen-only node with no TX pin at all. This controller uses that.
//   In listen-only the TWAI peripheral is NOT connected to the TX GPIO; the pin is a plain
//   GPIO output driven HIGH, which is CAN recessive. The same happens whenever the
//   controller stops, because the driver's own teardown leaves the pin floating.
//
//   This is defence in depth inside firmware. It is not the `TX_ENABLE` gate and does not
//   satisfy invariant 5 on its own: firmware that a bug has taken over can still drive the
//   pin low. Before the controller is constructed - from reset to app_main - nothing in
//   firmware holds the pin at all; a pull-up on the transceiver's TXD covers that window.
//
// Received frames are copied in the interrupt into a FreeRTOS queue the caller owns. A full
// queue drops the frame and counts it; the count is read with take_dropped_count().

#include "obduck/can/bus.hpp"
#include "obduck/can/frame.hpp"

#include "esp_twai_types.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace can_twai {

struct ReceivedFrame {
    can::Frame frame;
    // Milliseconds since boot, taken in the receive interrupt.
    uint32_t timestamp_ms = 0;
};

struct Pins {
    int tx_gpio = -1;
    int rx_gpio = -1;
};

// Frames the driver may hold at once: its queue plus the one in the hardware buffer.
constexpr std::size_t TX_QUEUE_DEPTH = 8;

class TwaiController : public can::Controller {
public:
    // Parks the TX pin HIGH immediately. `receive_queue` holds ReceivedFrame items.
    TwaiController(const Pins& pins, QueueHandle_t receive_queue);
    ~TwaiController() override;

    bool start(can::Bitrate bitrate, bool listen_only) override;
    void stop() override;
    can::ControllerTransmit transmit(const can::Frame& frame) override;
    can::ControllerStatus status() const override;

    bool is_started() const {
        return node_ != nullptr;
    }

    // Frames dropped because the receive queue was full, since the last call.
    uint32_t take_dropped_count();

    // Drives the TX pin as a GPIO output at the recessive level. Exposed so app_main can
    // call it before anything else runs; the constructor calls it too.
    static void park_tx_pin(int tx_gpio);

private:
    struct TxSlot {
        twai_frame_t frame;
        uint8_t data[can::CAN_MAX_DATA_BYTES];
        std::atomic<bool> in_use;
    };

    static bool on_rx_done(twai_node_handle_t handle, const twai_rx_done_event_data_t* event,
                           void* context);
    static bool on_tx_done(twai_node_handle_t handle, const twai_tx_done_event_data_t* event,
                           void* context);
    void release_all_tx_slots();

    Pins pins_;
    QueueHandle_t receive_queue_;
    twai_node_handle_t node_ = nullptr;
    std::atomic<uint32_t> dropped_count_{0};
    // One more than the driver can hold, so a slot is always free while the queue has room.
    TxSlot tx_slots_[TX_QUEUE_DEPTH + 2];
};

}  // namespace can_twai
}  // namespace obduck
