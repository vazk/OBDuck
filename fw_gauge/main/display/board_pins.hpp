#pragma once

// Waveshare ESP32-S3-Touch-AMOLED-1.43 pin map, and the owner's sign-off that it is right.
//
// THE NUMBERS BELOW ARE NOT THE SIGN-OFF.
//
// Every pin here was read off the vendor schematic and cross-checked against the vendor's
// own example code for this board. That makes them well-sourced; it does not make them true
// of the unit on the bench. The product name covers more than one build (the vendor lists
// SH8601/CO5300 panels and FT3168/FT6146 touch under the one SKU), and docs/10-display-ui.md
// records that the vendor's published pinout table has been wrong before: it listed a GPIO
// that does not exist on the ESP32-S3 and double-assigned two others.
//
// A plausible-looking number compiled into firmware is worse than an empty constant, because
// it looks like knowledge. Driving a QSPI clock onto a line that is actually something else
// is hardware damage, not a failed build. So the numbers are necessary and not sufficient:
// the firmware drives none of these lines until a person has checked them against the board
// in front of them and said so.
//
// THE SIGN-OFF IS OBDUCK_GAUGE_PINS_VERIFIED, AND IT IS THE OWNER'S TO MAKE.
//
// Until it is defined the firmware BUILDS AND BOOTS NORMALLY, and at boot it logs what to
// check and how to sign off, then runs everything except the display. It does not configure
// a single panel or touch GPIO, start the QSPI or I2C bus, or initialise LVGL: gauge_main.cpp
// never calls into display/ at all on that path.
//
// The check moved from compile time to boot time so that `make ci` can compile this code
// without anyone asserting something they have not checked. Nothing may define the macro on
// someone's behalf - not a build flag, not a script, not a CI job, not a compile check.
//
// TO SIGN OFF - see fw_gauge/README.md "Bring-up":
//   1. Confirm the board is the one named above, and which panel and touch it carries.
//   2. Compare the signals below with the vendor schematic, and with the unit where you can
//      reach it with a meter.
//   3. Uncomment the #define below and rebuild. That line is a person saying they checked.
//
// Step 3 is not paperwork. It is the difference between "these numbers came from somewhere"
// and "these numbers came from this board".

// Signed off by the owner on 2026-12-22, for the Waveshare ESP32-S3-Touch-AMOLED-1.43, on the
// evidence of the vendor schematic and the vendor's demo code agreeing on every pin, and of this
// unit's factory firmware driving its panel. The unit is in an enclosure, so no pin was metered.
#define OBDUCK_GAUGE_PINS_VERIFIED

#include <cstdint>

namespace obduck_gauge {
namespace board {

#if defined(OBDUCK_GAUGE_PINS_VERIFIED)
constexpr bool PINS_VERIFIED = true;
#else
constexpr bool PINS_VERIFIED = false;
#endif

// Not established: nobody has determined what this signal is wired to.
constexpr int PIN_UNSET = -1;

// Established, and the answer is that there is no such wire on this board. It has the same
// value because esp_lcd and esp_lcd_touch both read -1 as "not connected", but it is a
// finding rather than a gap, and the two must not be confused when reading this file.
constexpr int PIN_NOT_CONNECTED = -1;

// SOURCES. Two independent ones, and each pin below agrees in both.
//
//   [SCH]  ESP32-S3-Touch-AMOLED-1.43-Schematic.pdf, Altium output dated 2025-11-28, and the
//          earlier ESP32-S3-Touch-AMOLED-1.43.pdf dated 2025-01-14 (their Display sections are
//          identical). The MCU sheet labels its pins IO<n> and the Display sheet labels
//          OLED_*/TP_*, and the GPIO table printed on the schematic joins the two. So [SCH]
//          for those signals rests on that table, not on a continuous drawn wire.
//   [DEMO] Waveshare's ESP32-S3-AMOLED-1.43-Demo-V3.zip for this exact board:
//          ESP-IDF/07_LVGL_Test/main/example_qspi_with_ram.c and
//          components/touch_bsp/touch_bsp.c, and Arduino/examples/07_LVGL_Test/lcd_config.h.
//
// The published pinout table was not used as a source, for the reason given above. As read
// on 2026-11-08 its display and touch rows do agree with [SCH].

// Panel, QSPI.
constexpr int LCD_PIN_CS = 9;      // [SCH] IO9  = OLED_CS,   J9 pin 4.   [DEMO] GPIO_NUM_9
constexpr int LCD_PIN_SCLK = 10;   // [SCH] IO10 = OLED_CLK,  J9 pin 2.   [DEMO] GPIO_NUM_10
constexpr int LCD_PIN_DATA0 = 11;  // [SCH] IO11 = OLED_SIO0, J9 pin 14.  [DEMO] GPIO_NUM_11
constexpr int LCD_PIN_DATA1 = 12;  // [SCH] IO12 = OLED_SI1,  J9 pin 12.  [DEMO] GPIO_NUM_12
constexpr int LCD_PIN_DATA2 = 13;  // [SCH] IO13 = OLED_SI2,  J9 pin 10.  [DEMO] GPIO_NUM_13
constexpr int LCD_PIN_DATA3 = 14;  // [SCH] IO14 = OLED_SI3,  J9 pin 8.   [DEMO] GPIO_NUM_14
constexpr int LCD_PIN_RESET = 21;  // [SCH] IO21 = OLED_RESET, J9 pin 19. [DEMO] GPIO_NUM_21

// Tearing effect. [SCH] has no TE net; J9's unused pins carry no-connect marks. [DEMO] has no
// TE pin either. There is nothing to synchronise to on this board.
constexpr int LCD_PIN_TE = PIN_NOT_CONNECTED;

// Touch, I2C. [SCH] shows SDA and SCL shared with the QMI8658 IMU and the PCF85063 RTC, with
// 10 k pull-ups to 3V3 (R7, R8).
constexpr int TOUCH_PIN_SDA = 47;  // [SCH] IO47 = TP_SDA, J9 pin 5.  [DEMO] GPIO_NUM_47
constexpr int TOUCH_PIN_SCL = 48;  // [SCH] IO48 = TP_SCL, J9 pin 3.  [DEMO] GPIO_NUM_48

// [SCH] has no touch interrupt or touch reset net: J9 pins 7 and 9 are marked no-connect, and
// there is no TP_INT or TP_RST label anywhere on the sheet. [DEMO] defines both as -1 and polls.
constexpr int TOUCH_PIN_INT = PIN_NOT_CONNECTED;
constexpr int TOUCH_PIN_RESET = PIN_NOT_CONNECTED;

// Deliberately not constants, because this firmware must leave them alone:
//   GPIO42  OLED_EN on [SCH], but only through R9, which is marked NC. The panel enable (J9
//           pin 21) is held high by R2 instead, and [DEMO] never touches GPIO42.
//   GPIO19, GPIO20  USB D-, D+ (native USB-Serial-JTAG, through 22 R; no USB-UART bridge).
//   GPIO43, GPIO44  UART0 TXD, RXD, on the 4-pin header J10 (TXD through 499 R).

// A required signal still marked unset cannot be signed off. This is inert until someone
// defines the macro, and catches a half-finished edit at the moment it would start to matter.
static_assert(!PINS_VERIFIED ||
                  (LCD_PIN_CS >= 0 && LCD_PIN_SCLK >= 0 && LCD_PIN_DATA0 >= 0 &&
                   LCD_PIN_DATA1 >= 0 && LCD_PIN_DATA2 >= 0 && LCD_PIN_DATA3 >= 0 &&
                   LCD_PIN_RESET >= 0 && TOUCH_PIN_SDA >= 0 && TOUCH_PIN_SCL >= 0),
              "OBDUCK_GAUGE_PINS_VERIFIED is defined but a required pin is still unset");

// Panel geometry: 466 x 466, from docs/03-hardware.md, docs/10-display-ui.md and [DEMO].
constexpr uint16_t PANEL_WIDTH_PX = 466;
constexpr uint16_t PANEL_HEIGHT_PX = 466;

// A CO5300 addresses this glass six columns in from its origin. [DEMO] adds 0x06 to x when it
// reads any ID other than the SH8601's. An SH8601 needs no offset.
constexpr int CO5300_X_GAP_PX = 6;

// AMOLED brightness is a panel command (DCS 0x51), not a PWM backlight pin.
constexpr uint8_t DEFAULT_BRIGHTNESS = 0xA0;

// Touch address: 0x38 in [DEMO] (I2C_ADDR_FT3168) and the FocalTech default.
constexpr uint8_t TOUCH_I2C_ADDRESS = 0x38;

// The FT3168 datasheet allows 400 kbit/s. [DEMO] uses 300 kHz (Arduino) and 600 kHz (ESP-IDF);
// 300 kHz is the one that is both vendor-used and inside the datasheet limit.
constexpr uint32_t TOUCH_I2C_HZ = 300000;

// QSPI clock: the esp_lcd_sh8601 default, which is what [DEMO] runs. Raise it only with a
// scope on the bus.
constexpr uint32_t LCD_PIXEL_CLOCK_HZ = 40u * 1000u * 1000u;

// One partial render buffer, in lines. See the buffer note in gauge_lvgl.hpp.
constexpr uint16_t PARTIAL_BUFFER_LINES = 40;
constexpr uint32_t PARTIAL_BUFFER_BYTES =
    static_cast<uint32_t>(PANEL_WIDTH_PX) * PARTIAL_BUFFER_LINES * 2u;

}  // namespace board
}  // namespace obduck_gauge
