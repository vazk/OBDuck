#pragma once

// Panel bring-up over QSPI: identify the controller, then drive it.
//
// DEVICE ONLY. This file and its .cpp are the first half of the thin layer that pushes
// pixels; every decision about WHAT to push was made in lib_firmware/components/gauge_ui
// and tested on a laptop. Nothing here may grow a policy.
//
// ONE PRODUCT, TWO CONTROLLERS. The vendor lists "SH8601/CO5300" for the 1.43" board, and its
// own demo for this exact board reads the panel ID at boot and picks an init sequence and a
// column offset from it, through the one esp_lcd_sh8601 driver. This does the same, because
// the alternative is to drive whichever panel a given unit carries with the wrong sequence
// and say nothing. An ID that is neither controller is refused, loudly, and no pixels are
// sent. docs/03-hardware.md still says this rollout supports one panel: see the report that
// accompanied this code, which asks for a D-nnn.
//
// ESP-BSP WAS CHECKED FIRST, as docs/07-libraries.md requires. Neither espressif/esp-bsp nor
// waveshareteam/Waveshare-ESP32-components has a BSP for the 1.43" board, so the panel
// bring-up is this file's job. The closest thing, Waveshare's BSP for the 1.8" board, drives
// a different controller on different pins.

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

#include <cstddef>
#include <cstdint>

namespace obduck_gauge {
namespace display {

enum class PanelController : uint8_t {
    // The ID read back matches neither controller. Never driven.
    UNKNOWN = 0,
    SH8601,
    CO5300
};

const char* panel_controller_name(PanelController controller);

struct PanelIdentity {
    PanelController controller = PanelController::UNKNOWN;
    // RDID1, RDID2, RDID3 exactly as read. Reported even when the controller is known, because
    // RDID1 is a module-maker value and the owner needs it to recognise a third variant.
    uint8_t id1 = 0;
    uint8_t id2 = 0;
    uint8_t id3 = 0;
    // True when ID1 read 0xFF, which is also what an undriven data line reads through its
    // pull-up. The controller was then ASSUMED from the vendor's convention, not observed.
    bool assumed_from_no_response = false;
};

// Resets the panel and reads its ID over the single-wire command path.
//
// Must run before panel_init(): it uses the panel's lines as plain GPIO, and returns them
// released so the SPI peripheral can claim them. Returns ESP_ERR_NOT_SUPPORTED, with
// `identity_out` filled in, for an ID this firmware will not drive.
esp_err_t panel_identify(PanelIdentity& identity_out);

// Brings up the QSPI bus, the panel IO and the identified controller, and turns it on.
//
// `flush_done` is called from the SPI ISR when a draw_bitmap transfer completes.
esp_err_t panel_init(const PanelIdentity& identity, esp_lcd_panel_io_color_trans_done_cb_t flush_done,
                     void* user_context);

esp_err_t panel_deinit();

esp_lcd_panel_handle_t panel_handle();

// The identity panel_init() was given. UNKNOWN until then.
const PanelIdentity& panel_identity();

// DCS 0x51. AMOLED brightness is a panel command, not a backlight pin, so dimming static
// chrome costs a command and no hardware (docs/10-display-ui.md's burn-in list).
esp_err_t panel_set_brightness(uint8_t brightness);

}  // namespace display
}  // namespace obduck_gauge
