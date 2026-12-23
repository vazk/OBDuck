#pragma once

// The Gauge's USB device: TinyUSB with two named CDC-ACM interfaces, both always live.
//
//   interface 0  "OBDuck Gauge Console"  the Console product protocol (docs/17)
//   interface 2  "OBDuck Gauge log"      ESP-IDF log output, read-only
//
// A Gauge has no SLCAN, so unlike the Hub (fw_hub/main/hub_usb.hpp) it needs no build-time
// trade between the log and the product interface: esp_tinyusb's limit of two CDC interfaces
// fits exactly these two. The USB-C connector goes straight to the S3's native USB pins, so
// TinyUSB owning the PHY removes the USB-Serial-JTAG port; flashing needs the board put into
// download mode by hand (README.md). UART0, on header J10, stays the primary console.
//
// Nothing here touches the display. Provisioning must work on the unsigned path.

#include "obduck/usb_transport/product_session.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck_gauge {
namespace usb {

// Installs the USB device, brings up both CDC interfaces, and redirects stdout and stderr to
// the log interface. `product_receive` and `product_line_state` are called from the TinyUSB
// task with the product interface's bytes and connection edges.
using ProductReceiveHandler = void (*)(const uint8_t* bytes, std::size_t length);
using ProductLineStateHandler = void (*)(bool connected);

bool start(ProductReceiveHandler product_receive, ProductLineStateHandler product_line_state);

// The product interface's transmit path. Valid for the life of the program.
obduck::usb_transport::ByteOutput& product_output();

}  // namespace usb
}  // namespace obduck_gauge
