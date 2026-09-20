// FT3168 touch bring-up. DEVICE ONLY, NOT COMPILED BY DEFAULT, UNVERIFIED - see the header.

#include "display/touch_ft3168.hpp"

#include "display/board_pins.hpp"

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_log.h"

namespace obduck_gauge {
namespace display {
namespace {

const char* TAG = "gauge.touch";

i2c_master_bus_handle_t g_bus = nullptr;
esp_lcd_panel_io_handle_t g_io = nullptr;
esp_lcd_touch_handle_t g_touch = nullptr;

}  // namespace

esp_lcd_touch_handle_t touch_handle() {
    return g_touch;
}

esp_err_t touch_init() {
    if (g_touch != nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    const i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = static_cast<gpio_num_t>(board::TOUCH_PIN_SDA),
        .scl_io_num = static_cast<gpio_num_t>(board::TOUCH_PIN_SCL),
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        .flags = {
            .enable_internal_pullup = 1,
            .allow_pd = 0,
        },
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_config, &g_bus), TAG, "I2C bus init failed");

    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    io_config.dev_addr = board::TOUCH_I2C_ADDRESS;
    io_config.scl_speed_hz = board::TOUCH_I2C_HZ;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(g_bus, &io_config, &g_io), TAG,
                        "touch IO init failed");

    const esp_lcd_touch_config_t touch_config = {
        .x_max = board::PANEL_WIDTH_PX,
        .y_max = board::PANEL_HEIGHT_PX,
        .rst_gpio_num = static_cast<gpio_num_t>(board::TOUCH_PIN_RESET),
        .int_gpio_num = static_cast<gpio_num_t>(board::TOUCH_PIN_INT),
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
        .process_coordinates = nullptr,
        .interrupt_callback = nullptr,
        .user_data = nullptr,
        .driver_data = nullptr,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_ft5x06(g_io, &touch_config, &g_touch), TAG,
                        "FT3168 init failed (the FT5x06-family register map assumption may be "
                        "wrong for this part - see the header)");

    ESP_LOGI(TAG, "touch up at 0x%02x", static_cast<unsigned>(board::TOUCH_I2C_ADDRESS));
    return ESP_OK;
}

esp_err_t touch_deinit() {
    if (g_touch != nullptr) {
        esp_lcd_touch_del(g_touch);
        g_touch = nullptr;
    }
    if (g_io != nullptr) {
        esp_lcd_panel_io_del(g_io);
        g_io = nullptr;
    }
    if (g_bus != nullptr) {
        i2c_del_master_bus(g_bus);
        g_bus = nullptr;
    }
    return ESP_OK;
}

}  // namespace display
}  // namespace obduck_gauge
