#include "gauge_usb.hpp"

#include "esp_log.h"
#include "esp_mac.h"
#include "obduck/usb_transport/tinyusb_output.hpp"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_console.h"

#include <cstdio>

namespace obduck_gauge {
namespace usb {

namespace {

const char* TAG = "gauge_usb";

constexpr tinyusb_cdcacm_itf_t PRODUCT_CDC = TINYUSB_CDC_ACM_0;
constexpr tinyusb_cdcacm_itf_t LOG_CDC = TINYUSB_CDC_ACM_1;

// The same development allocation the Hub uses. Two devices on one laptop are told apart by
// their serial numbers.
constexpr uint16_t USB_VENDOR_ID = 0x303A;
constexpr uint16_t USB_PRODUCT_ID = 0x4001;
constexpr uint16_t USB_DEVICE_RELEASE = 0x0100;

enum InterfaceNumber : uint8_t {
    ITF_PRODUCT = 0,
    ITF_PRODUCT_DATA,
    ITF_LOG,
    ITF_LOG_DATA,
    ITF_TOTAL
};

enum StringIndex : uint8_t {
    STR_LANGUAGE = 0,
    STR_MANUFACTURER,
    STR_PRODUCT,
    STR_SERIAL,
    STR_PRODUCT_INTERFACE,
    STR_LOG,
    STR_COUNT
};

constexpr uint8_t EP_PRODUCT_NOTIFY = 0x81;
constexpr uint8_t EP_PRODUCT_OUT = 0x02;
constexpr uint8_t EP_PRODUCT_IN = 0x82;
constexpr uint8_t EP_LOG_NOTIFY = 0x83;
constexpr uint8_t EP_LOG_OUT = 0x04;
constexpr uint8_t EP_LOG_IN = 0x84;

constexpr uint16_t CONFIG_TOTAL_LEN = TUD_CONFIG_DESC_LEN + (2 * TUD_CDC_DESC_LEN);

const tusb_desc_device_t DEVICE_DESCRIPTOR = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    // Interface Association Descriptors group each CDC pair; esp_tinyusb requires this class
    // triple for a composite device that uses them.
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USB_VENDOR_ID,
    .idProduct = USB_PRODUCT_ID,
    .bcdDevice = USB_DEVICE_RELEASE,
    .iManufacturer = STR_MANUFACTURER,
    .iProduct = STR_PRODUCT,
    .iSerialNumber = STR_SERIAL,
    .bNumConfigurations = 1,
};

const uint8_t CONFIG_DESCRIPTOR[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_TOTAL, 0, CONFIG_TOTAL_LEN, 0, 100),
    TUD_CDC_DESCRIPTOR(ITF_PRODUCT, STR_PRODUCT_INTERFACE, EP_PRODUCT_NOTIFY, 8, EP_PRODUCT_OUT,
                       EP_PRODUCT_IN, 64),
    TUD_CDC_DESCRIPTOR(ITF_LOG, STR_LOG, EP_LOG_NOTIFY, 8, EP_LOG_OUT, EP_LOG_IN, 64),
};

const char LANGUAGE_ENGLISH_US[] = {0x09, 0x04};

// Twelve hex digits of the base MAC, so two Gauges on one laptop have distinct ports.
char serial_string[13] = "000000000000";

// docs/17-mvp-usb-protocol.md: "Interface descriptors must name the functions so the
// Console does not guess from serial-port order."
const char* STRING_DESCRIPTORS[STR_COUNT] = {
    LANGUAGE_ENGLISH_US,
    "OBDuck",
    "OBDuck Gauge (MVP prototype)",
    serial_string,
    "OBDuck Gauge Console",
    "OBDuck Gauge log",
};

ProductReceiveHandler product_receive_handler = nullptr;
ProductLineStateHandler product_line_state_handler = nullptr;

obduck::usb_transport::TinyUsbCdcOutput product_output_instance{PRODUCT_CDC};

void on_product_rx(int itf, cdcacm_event_t* event) {
    (void)event;
    uint8_t buffer[64];
    while (true) {
        std::size_t received = 0;
        if (tinyusb_cdcacm_read(static_cast<tinyusb_cdcacm_itf_t>(itf), buffer, sizeof(buffer),
                                &received) != ESP_OK ||
            received == 0) {
            return;
        }
        if (product_receive_handler != nullptr) {
            product_receive_handler(buffer, received);
        }
    }
}

void on_product_line_state(int itf, cdcacm_event_t* event) {
    (void)itf;
    if (product_line_state_handler != nullptr) {
        product_line_state_handler(event->line_state_changed_data.dtr);
    }
}

void fill_serial_string() {
    uint8_t mac[6] = {};
    if (esp_read_mac(mac, ESP_MAC_BASE) != ESP_OK) {
        return;
    }
    std::snprintf(serial_string, sizeof(serial_string), "%02X%02X%02X%02X%02X%02X", mac[0],
                  mac[1], mac[2], mac[3], mac[4], mac[5]);
}

}  // namespace

bool start(ProductReceiveHandler product_receive, ProductLineStateHandler product_line_state) {
    product_receive_handler = product_receive;
    product_line_state_handler = product_line_state;
    fill_serial_string();

    tinyusb_config_t config = {};
    config.port = TINYUSB_PORT_FULL_SPEED_0;
    config.phy.skip_setup = false;
    config.phy.self_powered = false;
    config.phy.vbus_monitor_io = -1;
    config.task.size = 4096;
    config.task.priority = 5;
    config.task.xCoreID = 0;
    config.descriptor.device = &DEVICE_DESCRIPTOR;
    config.descriptor.string = STRING_DESCRIPTORS;
    config.descriptor.string_count = STR_COUNT;
    config.descriptor.full_speed_config = CONFIG_DESCRIPTOR;
    if (tinyusb_driver_install(&config) != ESP_OK) {
        ESP_LOGE(TAG, "tinyusb_driver_install failed");
        return false;
    }

    tinyusb_config_cdcacm_t product_config = {};
    product_config.cdc_port = PRODUCT_CDC;
    product_config.callback_rx = &on_product_rx;
    product_config.callback_line_state_changed = &on_product_line_state;
    if (tinyusb_cdcacm_init(&product_config) != ESP_OK) {
        ESP_LOGE(TAG, "product CDC init failed");
        return false;
    }

    tinyusb_config_cdcacm_t log_config = {};
    log_config.cdc_port = LOG_CDC;
    if (tinyusb_cdcacm_init(&log_config) != ESP_OK) {
        ESP_LOGE(TAG, "log CDC init failed");
        return false;
    }
    if (tinyusb_console_init(LOG_CDC) != ESP_OK) {
        ESP_LOGE(TAG, "log redirect failed");
        return false;
    }
    return true;
}

obduck::usb_transport::ByteOutput& product_output() {
    return product_output_instance;
}

}  // namespace usb
}  // namespace obduck_gauge
