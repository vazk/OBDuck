#pragma once

// A ByteOutput over the ESP32-S3's built-in USB-Serial-JTAG port. Device-only, like
// tinyusb_output.hpp, and included by the application that gives this port the product
// protocol (D-070). That application installs the driver and owns the read side.
//
// Separate from product_session.hpp so the session stays buildable on the host.

#include "obduck/usb_transport/product_session.hpp"

#include "driver/usb_serial_jtag.h"
#include "freertos/FreeRTOS.h"

namespace obduck {
namespace usb_transport {

class UsbSerialJtagOutput : public ByteOutput {
public:
    bool queue(const uint8_t* bytes, std::size_t length) override {
        if (length == 0) {
            return true;
        }
        // All or nothing: a record split across two queue calls is corrupted if the second one
        // is dropped. The driver copies the whole buffer into its ring buffer or none of it, so a
        // short count only ever means zero.
        return usb_serial_jtag_write_bytes(bytes, length, 0) == static_cast<int>(length);
    }

    void flush() override {
        usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(FLUSH_TIMEOUT_MS));
    }

private:
    // Bounds the wait before a restart. The restart happens either way; this only gives the
    // commit response its chance to leave first (docs/17, transaction step 6).
    static constexpr uint32_t FLUSH_TIMEOUT_MS = 100;
};

}  // namespace usb_transport
}  // namespace obduck
