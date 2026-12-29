#pragma once

// FT3168 capacitive touch over I2C.
//
// DEVICE ONLY. There is no FT3168 driver in the component registry, so this uses
// esp_lcd_touch_ft5x06. What is known about that pairing, and from where:
//
//   - Waveshare's demo for this board reads 0x02 for the point count and then XH, XL, YH, YL
//     from 0x03..0x06, which is the FT5x06 layout. That is the whole of what it does, and all
//     this needs for coordinates.
//   - Waveshare's BSP for the ESP32-C6 1.8" board lists "FT3168/FT6146 through FT5x06 driver"
//     at 0x38 in its variant table, and its ESP32-S3 1.8" BSP also uses this component at
//     0x38. That is vendor precedent for the driver, on sibling boards rather than this one.
//   - The FT3168 datasheet (v0.6, preliminary) has no register map at all. The compatibility
//     is therefore precedent and matching read addresses, not a documented guarantee.
//   - The driver writes FT5x06 tuning registers (0x80..0x89) at init. The vendor demo does
//     not, and what they mean on an FT3168 is undocumented. If touch is present but
//     insensitive or erratic, this is the first thing to suspect.
//
// The product table also lists FT6146 for this SKU. The same two reads are expected to work
// there, and nothing here depends on which of the two is fitted.
//
// docs/10-display-ui.md's interaction model is the requirement this serves: horizontal
// swipe is the primary interaction because it needs no aiming, long-press opens settings mode
// (D-104) because a tap is what happens when you brush the screen over a bump, and targets are
// ~15 mm minimum. LVGL 9's own gesture recognition (LV_EVENT_GESTURE) does the swipe
// detection, so nothing here writes a recogniser.

#include "esp_err.h"
#include "esp_lcd_touch.h"

#include <cstdint>

namespace obduck_gauge {
namespace display {

struct TouchStatus {
    // The chip acknowledged its address at init.
    bool responding = false;
    // Raw register reads, logged so the owner can see which part this is. The FT3168
    // datasheet documents none of them; on the FT6x36 family these are chip ID, firmware
    // version and panel vendor.
    uint8_t reg_a3 = 0;
    uint8_t reg_a6 = 0;
    uint8_t reg_a8 = 0;
    uint32_t read_errors = 0;
    uint32_t presses = 0;
    uint16_t last_x = 0;
    uint16_t last_y = 0;
};

// A failure here leaves touch absent and the display running. It is logged by the caller.
esp_err_t touch_init();

esp_err_t touch_deinit();

// True while a finger is down, with its panel coordinates.
bool touch_read(uint16_t& x_out, uint16_t& y_out);

const TouchStatus& touch_status();

}  // namespace display
}  // namespace obduck_gauge
