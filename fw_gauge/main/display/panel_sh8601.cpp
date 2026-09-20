// SH8601 QSPI bring-up. DEVICE ONLY, NOT COMPILED BY DEFAULT - see the header.
//
// UNVERIFIED. No ESP32-S3-Touch-AMOLED-1.43 has been attached to the machine this was
// written on, so nothing below has been compiled against the registry component or run on a
// panel. Treat it as written-to-spec until a board proves otherwise.

#include "display/panel_sh8601.hpp"

#include "display/board_pins.hpp"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_sh8601.h"
#include "esp_log.h"

namespace obduck_gauge {
namespace display {
namespace {

const char* TAG = "gauge.panel";

constexpr spi_host_device_t LCD_HOST = SPI2_HOST;

// SH8601 speaks the 32-bit QSPI command format: one byte of prefix, the DCS command in the
// middle, and a dummy byte. The registry driver knows the encoding; these two widths are
// what tell esp_lcd to use it.
constexpr int LCD_CMD_BITS = 32;
constexpr int LCD_PARAM_BITS = 8;

esp_lcd_panel_io_handle_t g_io = nullptr;
esp_lcd_panel_handle_t g_panel = nullptr;

// The vendor init sequence lives in the registry driver, not here. Writing a second copy of
// somebody else's register table from memory is exactly how a display ends up almost
// working - the driver is a pinned dependency for a reason.
const sh8601_lcd_init_cmd_t* vendor_init_commands() {
    return nullptr;  // nullptr selects the driver's own default sequence.
}

}  // namespace

esp_lcd_panel_handle_t panel_handle() {
    return g_panel;
}

esp_err_t panel_init(esp_lcd_panel_io_color_trans_done_cb_t flush_done, void* user_context) {
    if (g_panel != nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    const spi_bus_config_t bus_config = SH8601_PANEL_BUS_QSPI_CONFIG(
        board::LCD_PIN_SCLK, board::LCD_PIN_DATA0, board::LCD_PIN_DATA1, board::LCD_PIN_DATA2,
        board::LCD_PIN_DATA3,
        // Largest single transfer: one partial buffer, in bytes. Sized from the buffer
        // strategy in gauge_lvgl.cpp rather than from a round number.
        static_cast<int>(board::PANEL_WIDTH_PX) * 40 * 2);
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus_config, SPI_DMA_CH_AUTO), TAG,
                        "QSPI bus init failed");

    esp_lcd_panel_io_spi_config_t io_config = SH8601_PANEL_IO_QSPI_CONFIG(
        board::LCD_PIN_CS, flush_done, user_context);
    io_config.pclk_hz = board::LCD_PIXEL_CLOCK_HZ;
    io_config.lcd_cmd_bits = LCD_CMD_BITS;
    io_config.lcd_param_bits = LCD_PARAM_BITS;
    ESP_RETURN_ON_ERROR(
        esp_lcd_new_panel_io_spi(reinterpret_cast<esp_lcd_spi_bus_handle_t>(LCD_HOST), &io_config,
                                 &g_io),
        TAG, "panel IO init failed");

    const sh8601_vendor_config_t vendor_config = {
        .init_cmds = vendor_init_commands(),
        .init_cmds_size = 0,
        .flags = {
            .use_qspi_interface = 1,
        },
    };

    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = board::LCD_PIN_RESET,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .flags = {
            .reset_active_high = 0,
        },
        .vendor_config = const_cast<sh8601_vendor_config_t*>(&vendor_config),
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_sh8601(g_io, &panel_config, &g_panel), TAG,
                        "SH8601 init failed");

    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(g_panel), TAG, "panel reset failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(g_panel), TAG, "panel init failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(g_panel, true), TAG, "display on failed");
    ESP_RETURN_ON_ERROR(panel_set_brightness(board::DEFAULT_BRIGHTNESS), TAG,
                        "brightness failed");

    ESP_LOGI(TAG, "SH8601 up: %ux%u, QSPI %u MHz", static_cast<unsigned>(board::PANEL_WIDTH_PX),
             static_cast<unsigned>(board::PANEL_HEIGHT_PX),
             static_cast<unsigned>(board::LCD_PIXEL_CLOCK_HZ / 1000000u));
    return ESP_OK;
}

esp_err_t panel_deinit() {
    if (g_panel != nullptr) {
        esp_lcd_panel_del(g_panel);
        g_panel = nullptr;
    }
    if (g_io != nullptr) {
        esp_lcd_panel_io_del(g_io);
        g_io = nullptr;
    }
    return spi_bus_free(LCD_HOST);
}

esp_err_t panel_set_brightness(uint8_t brightness) {
    if (g_io == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint8_t parameter[] = {brightness};
    return esp_lcd_panel_io_tx_param(g_io, 0x51, parameter, sizeof(parameter));
}

esp_err_t panel_read_id(uint8_t* id_out, size_t id_length) {
    if (g_io == nullptr || id_out == nullptr || id_length == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    // DCS 0x04, RDDID.
    return esp_lcd_panel_io_rx_param(g_io, 0x04, id_out, id_length);
}

}  // namespace display
}  // namespace obduck_gauge
