#include "obduck/usb_transport/product_pump.hpp"

#include "esp_log.h"
#include "esp_system.h"

namespace obduck {
namespace usb_transport {
namespace {

const char* TAG = "product_usb";

// How long the task sleeps with nothing to read, which is also how often a held reply is
// retried. A held reply means a stuck queue; nothing here is time-critical.
constexpr uint32_t IDLE_POLL_MS = 20;

// Pause between the commit response entering the queue and the restart, long enough for
// the host to take that response off the USB bus. The response has been QUEUED, which is what
// transaction step 6 requires; this only improves the odds it is also received.
constexpr uint32_t RESTART_SETTLE_MS = 300;

constexpr std::size_t READ_BLOCK_BYTES = 256;

}  // namespace

ProductPump::ProductPump(ProductSession& session, ByteOutput& output)
    : session_(session), output_(output) {}

bool ProductPump::start(const char* task_name, std::size_t stream_bytes, uint32_t stack_bytes,
                        UBaseType_t priority) {
    stream_ = xStreamBufferCreate(stream_bytes, 1);
    if (stream_ == nullptr) {
        return false;
    }
    return xTaskCreate(&ProductPump::task_entry, task_name, stack_bytes, this, priority,
                       nullptr) == pdPASS;
}

void ProductPump::task_entry(void* argument) {
    static_cast<ProductPump*>(argument)->run();
}

void ProductPump::received(const uint8_t* bytes, std::size_t length) {
    if (stream_ == nullptr || length == 0) {
        return;
    }
    // A bounded wait: the session task drains this far faster than USB fills it, unless a
    // flash erase is in progress, and then the Console is waiting for a reply anyway.
    const size_t sent = xStreamBufferSend(stream_, bytes, length, pdMS_TO_TICKS(20));
    if (sent != length) {
        overruns_.fetch_add(1);
    }
}

void ProductPump::line_state(bool connected) {
    line_connected_.store(connected);
    line_generation_.fetch_add(1);
}

void ProductPump::run() {
    uint8_t buffer[READ_BLOCK_BYTES];
    while (true) {
        // Edges first: a line-state change raced with bytes from the new connection must
        // reset the session before those bytes are parsed.
        const uint32_t generation = line_generation_.load();
        if (generation != seen_generation_) {
            seen_generation_ = generation;
            session_.set_connected(line_connected_.load());
        }

        const size_t received = xStreamBufferReceive(stream_, buffer, sizeof(buffer),
                                                     pdMS_TO_TICKS(IDLE_POLL_MS));
        if (received > 0) {
            session_.receive(buffer, received);
        }
        session_.service();

        if (session_.restart_due()) {
            ESP_LOGI(TAG, "configuration activated; restarting into it");
            output_.flush();
            vTaskDelay(pdMS_TO_TICKS(RESTART_SETTLE_MS));
            esp_restart();
        }
    }
}

}  // namespace usb_transport
}  // namespace obduck
