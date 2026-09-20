#pragma once

// Waveshare ESP32-S3-Touch-AMOLED-1.43 pin map.
//
// THIS FILE DELIBERATELY CONTAINS NO PIN NUMBERS, AND THAT IS THE POINT.
//
// docs/10-display-ui.md is explicit about this board:
//
//     "The published pinout table has errors - it lists GPIO49 (which does not exist on
//      ESP32-S3; the chip has GPIO0-21 and GPIO26-48), and it assigns GPIO9 to both display
//      CS and IMU INT, and GPIO38 to both display RST and SD CS. Trust the schematic, not
//      the wiki table. Verify every pin with a meter before committing a custom layout."
//
// A plausible-looking guess compiled into firmware is worse than an empty constant, because
// it looks like knowledge. Driving a QSPI clock onto a line that is actually the SD card's
// chip select, or asserting reset on the IMU interrupt, is hardware damage, not a failed
// build. So every constant below is -1 and the build refuses to proceed until somebody has
// filled them in from the schematic and said so.
//
// TO BRING UP A BOARD:
//   1. Read the signals off the SCHEMATIC, not the wiki pinout table.
//   2. Confirm each one with a meter on the actual unit in front of you.
//   3. Fill in the constants below.
//   4. Define OBDUCK_GAUGE_PINS_VERIFIED. That definition is a person saying they checked.
//
// Step 4 is not paperwork. It is the difference between "these numbers came from somewhere"
// and "these numbers came from this board".

#include <cstdint>

namespace obduck_gauge {
namespace board {

// -1 means "not established". Every one of them is.
constexpr int PIN_UNSET = -1;

// SH8601 panel, QSPI. The controller identity is fixed for this rollout (docs/03-hardware.md):
// bring-up reads the SH8601 ID as a hardware self-test, not to choose between drivers.
constexpr int LCD_PIN_CS = PIN_UNSET;
constexpr int LCD_PIN_SCLK = PIN_UNSET;
constexpr int LCD_PIN_DATA0 = PIN_UNSET;
constexpr int LCD_PIN_DATA1 = PIN_UNSET;
constexpr int LCD_PIN_DATA2 = PIN_UNSET;
constexpr int LCD_PIN_DATA3 = PIN_UNSET;
constexpr int LCD_PIN_RESET = PIN_UNSET;
// Tearing effect. Optional; PIN_UNSET disables TE synchronisation.
constexpr int LCD_PIN_TE = PIN_UNSET;

// FT3168 capacitive touch, I2C.
constexpr int TOUCH_PIN_SDA = PIN_UNSET;
constexpr int TOUCH_PIN_SCL = PIN_UNSET;
constexpr int TOUCH_PIN_INT = PIN_UNSET;
// Shared with the panel reset on some revisions. Check; do not assume.
constexpr int TOUCH_PIN_RESET = PIN_UNSET;

// Panel geometry. Not a guess - docs/03-hardware.md and docs/10-display-ui.md both state
// 466 x 466, and the graphics budget arithmetic below depends on it.
constexpr uint16_t PANEL_WIDTH_PX = 466;
constexpr uint16_t PANEL_HEIGHT_PX = 466;

// AMOLED brightness is a panel command (DCS 0x51), not a PWM backlight pin.
constexpr uint8_t DEFAULT_BRIGHTNESS = 0xA0;

// FT3168 sits at the FocalTech default address. Confirm on the bus before trusting it.
constexpr uint8_t TOUCH_I2C_ADDRESS = 0x38;
constexpr uint32_t TOUCH_I2C_HZ = 400000;

// QSPI clock. Start low, raise it with a scope on the bus - not by guessing.
constexpr uint32_t LCD_PIXEL_CLOCK_HZ = 40u * 1000u * 1000u;

#if !defined(OBDUCK_GAUGE_PINS_VERIFIED)
#error "fw_gauge/main/display/board_pins.hpp still holds PIN_UNSET for every signal. Fill them in from the board SCHEMATIC (the published pinout table is wrong - see docs/10-display-ui.md), verify each with a meter, then define OBDUCK_GAUGE_PINS_VERIFIED."
#endif

}  // namespace board
}  // namespace obduck_gauge
