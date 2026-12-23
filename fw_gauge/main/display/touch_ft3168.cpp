// FT3168 touch bring-up. DEVICE ONLY, UNVERIFIED ON HARDWARE - see the header.

#include "display/touch_ft3168.hpp"

#include "display/board_pins.hpp"

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch_ft5x06.h"
#include "esp_log.h"
#include "esp_timer.h"

namespace obduck_gauge {
namespace display {
namespace {

const char* TAG = "gauge.touch";

constexpr int I2C_PROBE_TIMEOUT_MS = 100;

// LVGL polls this every 33 ms and the driver logs each failed read. Three failures in a row
// drops the poll rate, so a dead chip does not bury the log the owner is trying to read.
constexpr uint32_t MAX_CONSECUTIVE_READ_ERRORS = 3;
constexpr uint32_t READ_RETRY_PERIOD_MS = 2000;

i2c_master_bus_handle_t g_bus = nullptr;
esp_lcd_panel_io_handle_t g_io = nullptr;
esp_lcd_touch_handle_t g_touch = nullptr;
TouchStatus g_status;
uint32_t g_consecutive_errors = 0;
uint32_t g_last_attempt_ms = 0;
bool g_finger_down = false;

uint32_t now_ms() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

uint16_t clamp_to(uint16_t value, uint16_t limit) {
    return value >= limit ? static_cast<uint16_t>(limit - 1) : value;
}

}  // namespace

const TouchStatus& touch_status() {
    return g_status;
}

esp_err_t touch_init() {
    if (g_touch != nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    i2c_master_bus_config_t bus_config = {};
    bus_config.i2c_port = I2C_NUM_0;
    bus_config.sda_io_num = static_cast<gpio_num_t>(board::TOUCH_PIN_SDA);
    bus_config.scl_io_num = static_cast<gpio_num_t>(board::TOUCH_PIN_SCL);
    bus_config.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_config.glitch_ignore_cnt = 7;
    bus_config.flags.enable_internal_pullup = 1;
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&bus_config, &g_bus), TAG, "I2C bus init failed");

    const esp_err_t probe = i2c_master_probe(g_bus, board::TOUCH_I2C_ADDRESS, I2C_PROBE_TIMEOUT_MS);
    if (probe != ESP_OK) {
        ESP_LOGE(TAG, "no touch controller answered at 0x%02x (%s)",
                 static_cast<unsigned>(board::TOUCH_I2C_ADDRESS), esp_err_to_name(probe));
        return ESP_ERR_NOT_FOUND;
    }

    // By hand, for the same C++ reason as the panel IO config in panel.cpp. The values are
    // ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG()'s, apart from the address and speed from board_pins.
    esp_lcd_panel_io_i2c_config_t io_config = {};
    io_config.dev_addr = board::TOUCH_I2C_ADDRESS;
    io_config.control_phase_bytes = 1;
    io_config.dc_bit_offset = 0;
    io_config.lcd_cmd_bits = 8;
    io_config.flags.disable_control_phase = 1;
    io_config.scl_speed_hz = board::TOUCH_I2C_HZ;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(g_bus, &io_config, &g_io), TAG,
                        "touch IO init failed");

    esp_lcd_touch_config_t touch_config = {};
    touch_config.x_max = board::PANEL_WIDTH_PX;
    touch_config.y_max = board::PANEL_HEIGHT_PX;
    touch_config.rst_gpio_num = static_cast<gpio_num_t>(board::TOUCH_PIN_RESET);
    touch_config.int_gpio_num = static_cast<gpio_num_t>(board::TOUCH_PIN_INT);
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_ft5x06(g_io, &touch_config, &g_touch), TAG,
                        "touch driver init failed");
    g_status.responding = true;

    // Informational. A failed read here is reported as zero and does not stop touch.
    esp_lcd_panel_io_rx_param(g_io, 0xA3, &g_status.reg_a3, 1);
    esp_lcd_panel_io_rx_param(g_io, 0xA6, &g_status.reg_a6, 1);
    esp_lcd_panel_io_rx_param(g_io, 0xA8, &g_status.reg_a8, 1);

    ESP_LOGI(TAG, "touch up at 0x%02x: reg A3=0x%02x A6=0x%02x A8=0x%02x",
             static_cast<unsigned>(board::TOUCH_I2C_ADDRESS), g_status.reg_a3, g_status.reg_a6,
             g_status.reg_a8);
    return ESP_OK;
}

bool touch_read(uint16_t& x_out, uint16_t& y_out) {
    if (g_touch == nullptr) {
        return false;
    }

    const uint32_t now = now_ms();
    if (g_consecutive_errors >= MAX_CONSECUTIVE_READ_ERRORS &&
        now - g_last_attempt_ms < READ_RETRY_PERIOD_MS) {
        return false;
    }
    g_last_attempt_ms = now;

    if (esp_lcd_touch_read_data(g_touch) != ESP_OK) {
        g_status.read_errors++;
        g_consecutive_errors++;
        g_finger_down = false;
        return false;
    }
    g_consecutive_errors = 0;

    esp_lcd_touch_point_data_t point = {};
    uint8_t point_count = 0;
    if (esp_lcd_touch_get_data(g_touch, &point, &point_count, 1) != ESP_OK || point_count == 0) {
        g_finger_down = false;
        return false;
    }

    x_out = clamp_to(point.x, board::PANEL_WIDTH_PX);
    y_out = clamp_to(point.y, board::PANEL_HEIGHT_PX);
    g_status.last_x = x_out;
    g_status.last_y = y_out;
    if (!g_finger_down) {
        g_status.presses++;
    }
    g_finger_down = true;
    return true;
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
    g_status = TouchStatus();
    return ESP_OK;
}

}  // namespace display
}  // namespace obduck_gauge
