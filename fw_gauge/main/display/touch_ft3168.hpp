#pragma once

// FT3168 capacitive touch over I2C.
//
// DEVICE ONLY, NOT COMPILED BY DEFAULT - see panel_sh8601.hpp for why.
//
// THERE IS NO FT3168 DRIVER IN THE COMPONENT REGISTRY. Checked: the espressif namespace has
// esp_lcd_touch_ft5x06 and the waveshareteam touch set covers AXS15260D, CST328, CST3530,
// CST9217 and HI8561 - no FocalTech FT3168. The FT3168 is a FocalTech part whose touch data
// registers follow the same layout as the FT5x06/FT6x36 family (0x02 point count, then six
// bytes per point from 0x03), which is why esp_lcd_touch_ft5x06 is the dependency named
// here rather than a hand-written I2C driver.
//
// THAT COMPATIBILITY IS AN ASSUMPTION AND IT IS NOT VERIFIED. No board has been attached.
// If the FT3168 on this unit disagrees about the register map, this is the file that has to
// change, and the fallback is a direct driver/i2c_master implementation of the same two
// reads. Confirm it on a bench before believing a gesture works.
//
// docs/10-display-ui.md's interaction model is the requirement this serves: horizontal
// swipe is the primary interaction because it needs no aiming, long-press opens a menu
// because a tap is what happens when you brush the screen over a bump, and targets are
// ~15 mm minimum. LVGL 9's own gesture recognition (LV_EVENT_GESTURE) does the swipe
// detection, so nothing here writes a recogniser.

#include "esp_err.h"
#include "esp_lcd_touch.h"

namespace obduck_gauge {
namespace display {

esp_err_t touch_init();

esp_err_t touch_deinit();

esp_lcd_touch_handle_t touch_handle();

}  // namespace display
}  // namespace obduck_gauge
