#pragma once

// The Hub's USB device: TinyUSB with two named CDC-ACM interfaces.
//
//   interface 0  "OBDuck Hub SLCAN"     LAWICEL SLCAN for CAN tools (D-038)
//   interface 2  "OBDuck Hub Console"   the Console product protocol (docs/17), the default
//                "OBDuck Hub log..."    the ESP-IDF log, in a diagnostics build instead
//
// docs/17-mvp-usb-protocol.md gives the Hub two CDC interfaces: SLCAN and the Console product
// protocol. esp_tinyusb caps a device at two CDC interfaces, so the development log does not
// get a third; CONFIG_OBDUCK_HUB_SECOND_CDC_LOG (main/Kconfig.projbuild) trades the product
// interface for the log in a build made for diagnosing a Hub on the bench. SLCAN is never
// multiplexed with either: docs/17 says so, and an SLCAN tool would misread anything else.
//
// In the default build, failures reach the owner through the protocol's human_detail: the
// partitions missing, a staging write failing, and a commit's reason for refusing, all named.
//
// Taking the native USB PHY for TinyUSB removes the USB-Serial-JTAG port, so the host cannot
// reset the chip into download mode by itself. Instead, opening the second interface at 1200
// baud reboots the Hub into its ROM bootloader (D-072), and tools/flash_board.py does that and
// then flashes. Without that, hold BOOT, tap RESET, release BOOT.

#include "obduck/usb_transport/product_session.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck_hub {
namespace usb {

// Called from the TinyUSB task with bytes the host wrote to the SLCAN interface.
using SlcanReceiveHandler = void (*)(const uint8_t* bytes, std::size_t length);

// Installs the USB device. In the diagnostics build it also redirects stdout and stderr to
// the second interface. `product_receive` and `product_line_state` are the product interface's
// bytes and connection edges, called from the TinyUSB task; both are ignored in the
// diagnostics build, where that interface is the log.
using ProductReceiveHandler = void (*)(const uint8_t* bytes, std::size_t length);
using ProductLineStateHandler = void (*)(bool connected);

bool start(SlcanReceiveHandler slcan_receive, ProductReceiveHandler product_receive,
           ProductLineStateHandler product_line_state);

// Queues bytes on the SLCAN interface. All or nothing: returns false and queues none when
// the TX FIFO lacks room, so a line is never split. Does not flush.
bool slcan_queue(const uint8_t* bytes, std::size_t length);

// Pushes whatever slcan_queue() queued towards the host without blocking.
void slcan_flush();

// Whether a host has the SLCAN port open (DTR asserted).
bool slcan_connected();

// The product interface's transmit path. Valid for the life of the program.
obduck::usb_transport::ByteOutput& product_output();

}  // namespace usb
}  // namespace obduck_hub
