#pragma once

// SH8601 panel bring-up over QSPI.
//
// DEVICE ONLY. This file and its .cpp are the first half of the thin layer that pushes
// pixels; every decision about WHAT to push was made in lib_firmware/components/gauge_ui
// and tested on a laptop. Nothing here may grow a policy.
//
// NOT COMPILED BY DEFAULT. See ../CMakeLists.txt and ../../README.md: it needs
// `espressif/esp_lcd_sh8601` from the component registry, and this repository pins every
// dependency in versions.json, which this work package does not own.
//
// ESP-BSP WAS CHECKED FIRST, as docs/07-libraries.md requires. It does not cover this
// board: espressif/esp-bsp has 26 BSPs and none is a Waveshare AMOLED, and the
// waveshareteam/Waveshare-ESP32-components BSP set has 1.32", 1.75", 1.8", 2.06" and 2.16"
// AMOLED boards but no 1.43". So the panel bring-up is genuinely this file's job; the
// registry does supply the SH8601 driver itself, which is why none of the init sequence is
// written out by hand below.

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

#include <cstdint>

namespace obduck_gauge {
namespace display {

// Brings up the QSPI bus, the panel IO and the SH8601 itself, and turns the display on.
//
// `flush_done` is called from the SPI ISR when a draw_bitmap transfer completes; it is what
// releases the LVGL flush. Pass nullptr for the bare bring-up path that draws synchronously.
esp_err_t panel_init(esp_lcd_panel_io_color_trans_done_cb_t flush_done, void* user_context);

esp_err_t panel_deinit();

esp_lcd_panel_handle_t panel_handle();

// DCS 0x51. AMOLED brightness is a panel command, not a backlight pin, so dimming static
// chrome costs a command and no hardware (docs/10-display-ui.md's burn-in list).
esp_err_t panel_set_brightness(uint8_t brightness);

// Reads the controller ID as a hardware self-test. docs/03-hardware.md: the controller
// identity is FIXED for this rollout, so this proves the board is wired and alive - it is
// not a mechanism for selecting between panel drivers, and must never become one.
esp_err_t panel_read_id(uint8_t* id_out, size_t id_length);

}  // namespace display
}  // namespace obduck_gauge
