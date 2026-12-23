#pragma once

// The Bridge's USB: the ESP32-S3's built-in USB-Serial-JTAG port, not TinyUSB (D-070, D-069).
//
// The Gauge's arrangement, for the same reasons. That port is a hardware block, so the host can
// reset the board and put it into download mode through it whatever the firmware is doing:
// flashing needs no buttons, and `idf.py monitor` can reset the board and show its boot log.
// The price is a single serial port. In the default build it carries the Console product
// protocol (docs/17): Hello, GetStatus, provisioning and the telemetry subscription. The
// diagnostics build (sdkconfig.diagnostics) gives it to the ESP-IDF log instead. UART0 carries
// the log in the default build, and boot messages and panics in both.
//
// The chip fixes the port's descriptors: it appears as Espressif's "USB JTAG/serial debug unit",
// not as an OBDuck device. A Bridge has one product port, so nothing is told apart by port order,
// and Hello says what is on it.

#include "obduck/usb_transport/product_session.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck_bridge {
namespace usb {

// `product_receive` is called from this file's read task with the port's bytes, and
// `product_line_state` on each edge of the host connection.
using ProductReceiveHandler = void (*)(const uint8_t* bytes, std::size_t length);
using ProductLineStateHandler = void (*)(bool connected);

// Installs the USB-Serial-JTAG driver and starts the read task. In the diagnostics build it
// installs nothing, because the ESP-IDF console owns the port.
bool start(ProductReceiveHandler product_receive, ProductLineStateHandler product_line_state);

// The product protocol's transmit path. Valid for the life of the program.
obduck::usb_transport::ByteOutput& product_output();

}  // namespace usb
}  // namespace obduck_bridge
