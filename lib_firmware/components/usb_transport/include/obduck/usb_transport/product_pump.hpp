#pragma once

// The device-side glue that drives a ProductSession: a FreeRTOS task, fed through a stream
// buffer from whatever USB callback the application has. Device-only, compiled only under
// ESP-IDF, holds no protocol logic.
//
// Why a task of its own rather than running the session in the TinyUSB callback: a
// CommitProvision writes flash and takes hundreds of milliseconds, which must not stall USB
// while other interfaces are live (the Hub's SLCAN).
//
// Threading:
//   received() and line_state() are called from the TinyUSB task.
//   The session is only ever touched by the pump's own task.

#include "obduck/usb_transport/product_session.hpp"

#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace usb_transport {

class ProductPump {
public:
    ProductPump(ProductSession& session, ByteOutput& output);

    // Starts the task. False if the stream buffer or task could not be created.
    bool start(const char* task_name, std::size_t stream_bytes, uint32_t stack_bytes,
               UBaseType_t priority);

    // Bytes the host wrote. Call from the USB receive path only; a burst that overruns the
    // stream buffer is dropped, which the record framing's next delimiter recovers from.
    void received(const uint8_t* bytes, std::size_t length);

    // DTR or re-enumeration. Call from the USB line-state callback.
    void line_state(bool connected);

    uint32_t overruns() const {
        return overruns_.load();
    }

private:
    static void task_entry(void* argument);
    void run();

    ProductSession& session_;
    ByteOutput& output_;
    StreamBufferHandle_t stream_ = nullptr;

    std::atomic<uint32_t> line_generation_{0};
    std::atomic<bool> line_connected_{false};
    uint32_t seen_generation_ = 0;
    std::atomic<uint32_t> overruns_{0};
};

}  // namespace usb_transport
}  // namespace obduck
