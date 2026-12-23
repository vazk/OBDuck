#include "bridge_usb.hpp"

#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "obduck/usb_transport/usb_serial_jtag_output.hpp"
#include "sdkconfig.h"

namespace obduck_bridge {
namespace usb {

namespace {

const char* TAG = "bridge_usb";

obduck::usb_transport::UsbSerialJtagOutput product_output_instance;

#if !CONFIG_OBDUCK_BRIDGE_USB_LOG

// A product record is at most 2076 bytes and is queued whole or not at all, so the transmit
// buffer holds one with room to spare. The receive side only has to outpace the read task.
constexpr uint32_t TX_BUFFER_BYTES = 4096;
constexpr uint32_t RX_BUFFER_BYTES = 1024;
constexpr uint32_t READ_TASK_STACK_BYTES = 3072;
constexpr UBaseType_t READ_TASK_PRIORITY = 5;
constexpr uint32_t READ_WAIT_MS = 20;

ProductReceiveHandler product_receive_handler = nullptr;
ProductLineStateHandler product_line_state_handler = nullptr;

// The port can tell only whether a host is sending USB frames, not whether a program has it
// open. So the edges reported here are a cable attached or removed, and a session survives a
// tool closing and reopening the port. That is safe because a connection edge only resets the
// framing (usb_transport/product_session.cpp), and the tool sends a record delimiter before its
// first Hello for the same reason.
void read_task(void* argument) {
    (void)argument;
    uint8_t buffer[64];
    bool connected = false;
    while (true) {
        const bool now_connected = usb_serial_jtag_is_connected();
        if (now_connected != connected) {
            connected = now_connected;
            if (product_line_state_handler != nullptr) {
                product_line_state_handler(connected);
            }
        }
        const int received =
            usb_serial_jtag_read_bytes(buffer, sizeof(buffer), pdMS_TO_TICKS(READ_WAIT_MS));
        if (received > 0 && product_receive_handler != nullptr) {
            product_receive_handler(buffer, static_cast<std::size_t>(received));
        }
    }
}

#endif

}  // namespace

bool start(ProductReceiveHandler product_receive, ProductLineStateHandler product_line_state) {
#if CONFIG_OBDUCK_BRIDGE_USB_LOG
    (void)product_receive;
    (void)product_line_state;
    ESP_LOGW(TAG, "diagnostics build: the USB port carries the log, so this Bridge can be "
                  "neither provisioned nor watched");
    return true;
#else
    product_receive_handler = product_receive;
    product_line_state_handler = product_line_state;

    usb_serial_jtag_driver_config_t config = {};
    config.tx_buffer_size = TX_BUFFER_BYTES;
    config.rx_buffer_size = RX_BUFFER_BYTES;
    if (usb_serial_jtag_driver_install(&config) != ESP_OK) {
        ESP_LOGE(TAG, "usb_serial_jtag_driver_install failed");
        return false;
    }
    if (xTaskCreate(read_task, "bridge_usb", READ_TASK_STACK_BYTES, nullptr, READ_TASK_PRIORITY,
                    nullptr) != pdPASS) {
        ESP_LOGE(TAG, "could not start the USB read task");
        return false;
    }
    return true;
#endif
}

obduck::usb_transport::ByteOutput& product_output() {
    return product_output_instance;
}

}  // namespace usb
}  // namespace obduck_bridge
