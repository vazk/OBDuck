// Panel identification and QSPI bring-up. DEVICE ONLY - see the header.
//
// UNVERIFIED ON HARDWARE. No board has run this. The sequences below come from the vendor's
// demo for this exact board, the SH8601 and CO5300 datasheets and the esp_lcd_sh8601 source.

#include "display/panel.hpp"

#include "display/board_pins.hpp"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_sh8601.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <initializer_list>

namespace obduck_gauge {
namespace display {
namespace {

const char* TAG = "gauge.panel";

constexpr spi_host_device_t LCD_HOST = SPI2_HOST;

// Both controllers take a 32-bit command phase on one wire: opcode, 0x00, the DCS command,
// 0x00. 0x02 writes a register and 0x03 reads one (0x32 is the 4-wire pixel write, which the
// driver issues itself).
constexpr int QSPI_OPCODE_WRITE = 0x02;
constexpr uint8_t QSPI_OPCODE_READ = 0x03;

constexpr uint8_t DCS_RDID1 = 0xDA;
constexpr uint8_t DCS_RDID2 = 0xDB;
constexpr uint8_t DCS_RDID3 = 0xDC;
constexpr int DCS_WRDISBV = 0x51;

// RDID1 values. 0x86 is the vendor demo's SH8601_ID; the SH8601 datasheet makes this byte a
// module-maker OTP value, so it identifies this module rather than the silicon in general.
// 0x33 is the CO5300 datasheet's default. 0xFF is the vendor demo's CO5300_ID, and since a
// floating line reads 0xFF too it is treated as an assumption rather than an observation.
constexpr uint8_t RDID1_SH8601 = 0x86;
constexpr uint8_t RDID1_CO5300 = 0x33;
constexpr uint8_t RDID1_NO_RESPONSE = 0xFF;

constexpr int ID_READ_ATTEMPTS = 3;
constexpr uint32_t RESET_STEP_MS = 120;

// The vendor's init sequences for this board, verbatim. The registry driver's own default
// (vendor_specific_init_default) is written for a different panel and is not used.
const uint8_t TE_SCANLINE[] = {0x01, 0xD1};
const uint8_t ZERO[] = {0x00};
const uint8_t BRIGHTNESS_CTRL[] = {0x20};
const uint8_t SPI_MODE_CO5300[] = {0x80};
const uint8_t HBM_BRIGHTNESS_MAX[] = {0xFF};

const sh8601_lcd_init_cmd_t SH8601_INIT_CMDS[] = {
    {0x11, nullptr, 0, 120},
    {0x44, TE_SCANLINE, sizeof(TE_SCANLINE), 0},
    {0x35, ZERO, sizeof(ZERO), 0},
    {0x53, BRIGHTNESS_CTRL, sizeof(BRIGHTNESS_CTRL), 10},
    {0x51, ZERO, sizeof(ZERO), 10},
    {0x29, nullptr, 0, 10},
};

const sh8601_lcd_init_cmd_t CO5300_INIT_CMDS[] = {
    {0x11, nullptr, 0, 80},
    {0xC4, SPI_MODE_CO5300, sizeof(SPI_MODE_CO5300), 0},
    {0x53, BRIGHTNESS_CTRL, sizeof(BRIGHTNESS_CTRL), 1},
    {0x63, HBM_BRIGHTNESS_MAX, sizeof(HBM_BRIGHTNESS_MAX), 1},
    {0x51, ZERO, sizeof(ZERO), 1},
    {0x29, nullptr, 0, 10},
};

esp_lcd_panel_io_handle_t g_io = nullptr;
esp_lcd_panel_handle_t g_panel = nullptr;
PanelIdentity g_identity;

gpio_num_t pin(int number) {
    return static_cast<gpio_num_t>(number);
}

constexpr uint64_t pin_mask(int number) {
    return 1ULL << number;
}

PanelController classify_rdid1(uint8_t id1) {
    switch (id1) {
        case RDID1_SH8601:
            return PanelController::SH8601;
        case RDID1_CO5300:
        case RDID1_NO_RESPONSE:
            return PanelController::CO5300;
        default:
            return PanelController::UNKNOWN;
    }
}

void write_byte_d0(uint8_t value) {
    for (int bit = 7; bit >= 0; bit--) {
        gpio_set_level(pin(board::LCD_PIN_DATA0), (value >> bit) & 0x01u);
        gpio_set_level(pin(board::LCD_PIN_SCLK), 0);
        gpio_set_level(pin(board::LCD_PIN_SCLK), 1);
    }
}

// One register read over the 1-wire command path, by hand.
//
// The panel answers on D0, and esp_lcd cannot read that: a half-duplex read samples MISO
// (D1) unless the device is in 3-wire mode, and the QSPI panel IO is not. That is why the
// vendor's demo bit-bangs this too. The clocking below is its SPI_ReadData_Continue.
uint8_t read_register(uint8_t reg) {
    gpio_set_level(pin(board::LCD_PIN_CS), 0);
    esp_rom_delay_us(1);

    write_byte_d0(QSPI_OPCODE_READ);
    write_byte_d0(0x00);
    write_byte_d0(reg);
    write_byte_d0(0x00);

    // Hi-Z from the host's side before the panel starts driving, with the pull-up the vendor
    // uses so an absent panel reads as 0xFF rather than as noise.
    gpio_set_direction(pin(board::LCD_PIN_DATA0), GPIO_MODE_INPUT);
    gpio_set_pull_mode(pin(board::LCD_PIN_DATA0), GPIO_PULLUP_ONLY);

    uint8_t value = 0;
    for (int bit = 0; bit < 8; bit++) {
        gpio_set_level(pin(board::LCD_PIN_SCLK), 0);
        esp_rom_delay_us(1);
        value = static_cast<uint8_t>((value << 1) | (gpio_get_level(pin(board::LCD_PIN_DATA0)) & 1));
        gpio_set_level(pin(board::LCD_PIN_SCLK), 1);
        esp_rom_delay_us(1);
    }

    gpio_set_level(pin(board::LCD_PIN_CS), 1);
    gpio_set_direction(pin(board::LCD_PIN_DATA0), GPIO_MODE_OUTPUT);
    return value;
}

// The most common of three readings, so one glitch cannot pick the wrong init sequence.
// Reports failure when all three differ.
bool stable_rdid1(uint8_t& id1_out) {
    uint8_t readings[ID_READ_ATTEMPTS];
    for (int attempt = 0; attempt < ID_READ_ATTEMPTS; attempt++) {
        readings[attempt] = read_register(DCS_RDID1);
    }
    if (readings[0] == readings[1] || readings[0] == readings[2]) {
        id1_out = readings[0];
        return true;
    }
    if (readings[1] == readings[2]) {
        id1_out = readings[1];
        return true;
    }
    ESP_LOGE(TAG, "panel RDID1 unstable: 0x%02x 0x%02x 0x%02x", readings[0], readings[1],
             readings[2]);
    id1_out = readings[0];
    return false;
}

void release_panel_lines() {
    for (int number : {board::LCD_PIN_CS, board::LCD_PIN_SCLK, board::LCD_PIN_DATA0,
                       board::LCD_PIN_DATA1, board::LCD_PIN_DATA2, board::LCD_PIN_DATA3,
                       board::LCD_PIN_RESET}) {
        gpio_reset_pin(pin(number));
    }
}

}  // namespace

const char* panel_controller_name(PanelController controller) {
    switch (controller) {
        case PanelController::SH8601:
            return "SH8601";
        case PanelController::CO5300:
            return "CO5300";
        case PanelController::UNKNOWN:
            break;
    }
    return "UNKNOWN";
}

esp_lcd_panel_handle_t panel_handle() {
    return g_panel;
}

const PanelIdentity& panel_identity() {
    return g_identity;
}

esp_err_t panel_identify(PanelIdentity& identity_out) {
    identity_out = PanelIdentity();

    const gpio_config_t output_config = {
        .pin_bit_mask = pin_mask(board::LCD_PIN_CS) | pin_mask(board::LCD_PIN_SCLK) |
                        pin_mask(board::LCD_PIN_DATA0) | pin_mask(board::LCD_PIN_DATA1) |
                        pin_mask(board::LCD_PIN_DATA2) | pin_mask(board::LCD_PIN_DATA3) |
                        pin_mask(board::LCD_PIN_RESET),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&output_config), TAG, "panel GPIO setup failed");

    // Idle high before reset. The vendor leaves CS low and never frames its read; a CS edge
    // for each transaction is what both datasheets ask for.
    gpio_set_level(pin(board::LCD_PIN_CS), 1);
    gpio_set_level(pin(board::LCD_PIN_SCLK), 1);

    // D1 to D3 are not used on the command path. The vendor leaves them driven low.
    gpio_set_level(pin(board::LCD_PIN_DATA1), 0);
    gpio_set_level(pin(board::LCD_PIN_DATA2), 0);
    gpio_set_level(pin(board::LCD_PIN_DATA3), 0);

    gpio_set_level(pin(board::LCD_PIN_RESET), 1);
    vTaskDelay(pdMS_TO_TICKS(RESET_STEP_MS));
    gpio_set_level(pin(board::LCD_PIN_RESET), 0);
    vTaskDelay(pdMS_TO_TICKS(RESET_STEP_MS));
    gpio_set_level(pin(board::LCD_PIN_RESET), 1);
    vTaskDelay(pdMS_TO_TICKS(RESET_STEP_MS));

    uint8_t id1 = 0;
    const bool id1_stable = stable_rdid1(id1);
    identity_out.id2 = read_register(DCS_RDID2);
    identity_out.id3 = read_register(DCS_RDID3);
    identity_out.id1 = id1;

    release_panel_lines();

    if (id1_stable) {
        identity_out.controller = classify_rdid1(id1);
        identity_out.assumed_from_no_response = (id1 == RDID1_NO_RESPONSE);
    }

    ESP_LOGI(TAG, "panel ID: RDID1=0x%02x RDID2=0x%02x RDID3=0x%02x -> %s", identity_out.id1,
             identity_out.id2, identity_out.id3, panel_controller_name(identity_out.controller));

    if (identity_out.controller == PanelController::UNKNOWN) {
        ESP_LOGE(TAG, "****************************************************************");
        ESP_LOGE(TAG, "* PANEL REFUSED: RDID1=0x%02x is neither SH8601 (0x%02x) nor CO5300 (0x%02x).",
                 identity_out.id1, RDID1_SH8601, RDID1_CO5300);
        ESP_LOGE(TAG, "* No init sequence and no pixels will be sent to it.");
        ESP_LOGE(TAG, "* If the value is stable and this really is the 1.43\" board, it is a");
        ESP_LOGE(TAG, "* variant nobody has qualified: record the three ID bytes above.");
        ESP_LOGE(TAG, "****************************************************************");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (identity_out.assumed_from_no_response) {
        ESP_LOGW(TAG, "****************************************************************");
        ESP_LOGW(TAG, "* RDID1 read 0xFF: the data line was never driven low.");
        ESP_LOGW(TAG, "* The vendor demo treats that as CO5300, so this does too, but it");
        ESP_LOGW(TAG, "* is an ASSUMPTION: a dead or unconnected panel reads the same.");
        ESP_LOGW(TAG, "* A dark screen here means a wiring or panel problem, not a CO5300.");
        ESP_LOGW(TAG, "****************************************************************");
    }
    return ESP_OK;
}

esp_err_t panel_init(const PanelIdentity& identity, esp_lcd_panel_io_color_trans_done_cb_t flush_done,
                     void* user_context) {
    if (g_panel != nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (identity.controller == PanelController::UNKNOWN) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    // Filled in by hand: the driver's *_CONFIG() macros are C designated initialisers in an
    // order C++ will not accept. The values are the macros', and the demo's.
    spi_bus_config_t bus_config = {};
    bus_config.sclk_io_num = board::LCD_PIN_SCLK;
    bus_config.data0_io_num = board::LCD_PIN_DATA0;
    bus_config.data1_io_num = board::LCD_PIN_DATA1;
    bus_config.data2_io_num = board::LCD_PIN_DATA2;
    bus_config.data3_io_num = board::LCD_PIN_DATA3;
    bus_config.data4_io_num = -1;
    bus_config.data5_io_num = -1;
    bus_config.data6_io_num = -1;
    bus_config.data7_io_num = -1;
    bus_config.max_transfer_sz = static_cast<int>(board::PARTIAL_BUFFER_BYTES);
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus_config, SPI_DMA_CH_AUTO), TAG,
                        "QSPI bus init failed");

    esp_lcd_panel_io_spi_config_t io_config = {};
    io_config.cs_gpio_num = board::LCD_PIN_CS;
    io_config.dc_gpio_num = -1;
    io_config.spi_mode = 0;
    io_config.pclk_hz = board::LCD_PIXEL_CLOCK_HZ;
    io_config.trans_queue_depth = 10;
    io_config.on_color_trans_done = flush_done;
    io_config.user_ctx = user_context;
    io_config.lcd_cmd_bits = 32;
    io_config.lcd_param_bits = 8;
    io_config.flags.quad_mode = 1;
    ESP_RETURN_ON_ERROR(
        esp_lcd_new_panel_io_spi(static_cast<esp_lcd_spi_bus_handle_t>(LCD_HOST), &io_config, &g_io),
        TAG, "panel IO init failed");

    const bool is_sh8601 = identity.controller == PanelController::SH8601;
    sh8601_vendor_config_t vendor_config = {};
    vendor_config.init_cmds = is_sh8601 ? SH8601_INIT_CMDS : CO5300_INIT_CMDS;
    vendor_config.init_cmds_size =
        static_cast<uint16_t>(is_sh8601 ? sizeof(SH8601_INIT_CMDS) / sizeof(SH8601_INIT_CMDS[0])
                                        : sizeof(CO5300_INIT_CMDS) / sizeof(CO5300_INIT_CMDS[0]));
    vendor_config.flags.use_qspi_interface = 1;

    esp_lcd_panel_dev_config_t panel_config = {};
    panel_config.reset_gpio_num = board::LCD_PIN_RESET;
    panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
    panel_config.bits_per_pixel = 16;
    panel_config.vendor_config = &vendor_config;

    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_sh8601(g_io, &panel_config, &g_panel), TAG,
                        "panel driver init failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(g_panel), TAG, "panel reset failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(g_panel), TAG, "panel init failed");
    if (!is_sh8601) {
        ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(g_panel, board::CO5300_X_GAP_PX, 0), TAG,
                            "panel gap failed");
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(g_panel, true), TAG, "display on failed");
    ESP_RETURN_ON_ERROR(panel_set_brightness(board::DEFAULT_BRIGHTNESS), TAG, "brightness failed");

    g_identity = identity;
    ESP_LOGI(TAG, "%s up: %ux%u, QSPI %u MHz, x offset %d", panel_controller_name(identity.controller),
             static_cast<unsigned>(board::PANEL_WIDTH_PX), static_cast<unsigned>(board::PANEL_HEIGHT_PX),
             static_cast<unsigned>(board::LCD_PIXEL_CLOCK_HZ / 1000000u),
             is_sh8601 ? 0 : board::CO5300_X_GAP_PX);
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
    g_identity = PanelIdentity();
    return spi_bus_free(LCD_HOST);
}

esp_err_t panel_set_brightness(uint8_t brightness) {
    if (g_io == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint8_t parameter[] = {brightness};
    // The QSPI command encoding is the caller's job here: esp_lcd sends these 32 bits as they
    // stand, and only the driver's own commands get it for free.
    return esp_lcd_panel_io_tx_param(g_io, (QSPI_OPCODE_WRITE << 24) | (DCS_WRDISBV << 8), parameter,
                                     sizeof(parameter));
}

}  // namespace display
}  // namespace obduck_gauge
