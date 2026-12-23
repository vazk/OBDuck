#pragma once

// The Gauge's USB: the ESP32-S3's built-in USB-Serial-JTAG port, not TinyUSB (D-070).
//
// That port is a hardware block, so the host can reset the board and put it into download mode
// through it whatever the firmware is doing: flashing needs no buttons, and `idf.py monitor`
// can reset the board and show its boot log. The price is a single serial port. In the default
// build it carries the Console product protocol (docs/17). The diagnostics build
// (sdkconfig.diagnostics) gives it to the ESP-IDF log instead, as the Hub's diagnostics build
// does (fw_hub/main/hub_usb.hpp). UART0, on header J10, carries the log in the default build,
// and boot messages and panics in both.
//
// The chip fixes the port's descriptors: it appears as Espressif's "USB JTAG/serial debug unit",
// not as an OBDuck device. A Gauge has one product port, so nothing is told apart by port order,
// and Hello says what is on it.
//
// Nothing here touches the display. Provisioning must work on the unsigned path.

#include "obduck/usb_transport/product_session.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck_gauge {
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
}  // namespace obduck_gauge
