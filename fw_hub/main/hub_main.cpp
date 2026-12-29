// Hub (device A) application entry point. MVP-PLAN.md step 1, passive CAN capture over SLCAN,
// and step 4b, RT from a simulated source over the radio (hub_radio.hpp).
//
// Keep this file thin. It wires these things together and decides nothing:
//
//   TWAI controller  ->  receive queue  ->  can_rx task  ->  slcan::Session  ->  SLCAN CDC
//   SLCAN CDC  ->  TinyUSB task  ->  slcan::Session  ->  can::Bus  ->  TWAI controller
//   active bundle  ->  hub_radio  ->  rt_publisher  ->  radio_session  ->  ESP-NOW
//                      (radio_runner: RT, then ctl answers to the roster's Gauges, which
//                       ask GetStatus; the Hub only answers)
//                                         |
//                                         +->  hub_console (the Hub's own RT as TelemetryEvent)
//                                                ->  product_stack  ->  Console product CDC
//   Console product CDC  ->  product_stack (ExecuteCommand, D-082)  ->  hub_console
//                        ->  rt_publisher (SetStreaming, for the current boot only)
//
// The radio shares nothing with the CAN path: it reads the provisioned dictionary, not the
// bus, until step 2 defines the runtime telemetry plan (D-068, D-069).
//
// Every rule about what may be transmitted lives in lib_firmware `can` and `slcan`, where it
// is host-tested. Anything written here instead is code that can only be tested on hardware
// (CLAUDE.md, PROJECT.md invariant 9).
//
// Invariant 5 on this board. The Hub powers on in CAN mode 0, listen-only. No TX gate is
// fitted (board_pins.hpp), so the gates read disabled and modes 1 and 2 cannot be entered:
// nothing on this build can make the Hub transmit. Nothing here requests a mode change at
// all. The product protocol does not change that: its dispatcher answers SetCanMode and
// SetDiagnosticPoller UNSUPPORTED in this build (usb_protocol's is_implemented_in_g2), and the
// product_stack component holds no path to `can` at all.

#include "board_pins.hpp"
#include "hub_console.hpp"
#include "hub_radio.hpp"
#include "hub_usb.hpp"

#include "obduck/can/bus.hpp"
#include "obduck/can/mode.hpp"
#include "obduck/can_twai/can_twai.hpp"
#include "obduck/product_stack/product_stack.hpp"
#include "obduck/slcan/slcan.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "provisioning.pb.h"

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <new>

namespace {

const char* TAG = "hub";

constexpr std::size_t RECEIVE_QUEUE_DEPTH = 256;
constexpr uint32_t STATUS_INTERVAL_MS = 10000;

// SLCAN `V` answer: hardware 01 is the MVP prototype board, software 01 is this step 1 build.
constexpr uint8_t SLCAN_HARDWARE_VERSION = 0x01;
constexpr uint8_t SLCAN_SOFTWARE_VERSION = 0x01;

QueueHandle_t receive_queue = nullptr;
SemaphoreHandle_t session_lock = nullptr;

// Constructed once in app_main and never destroyed. Static storage, not the heap, so the
// objects outlive every task that uses them by construction.
alignas(obduck::can_twai::TwaiController) unsigned char controller_storage[sizeof(
    obduck::can_twai::TwaiController)];
alignas(obduck::can::Bus) unsigned char bus_storage[sizeof(obduck::can::Bus)];
alignas(obduck::slcan::Session) unsigned char session_storage[sizeof(obduck::slcan::Session)];

obduck::can_twai::TwaiController* controller = nullptr;
obduck::can::Bus* bus = nullptr;
obduck::slcan::Session* session = nullptr;

// Why the chip last reset. This board brings out no UART, so a panic's own message is never
// seen; the status line carrying the reason is how a crash shows up at all.
esp_reset_reason_t last_reset_reason = ESP_RST_UNKNOWN;

const char* reset_reason_name(esp_reset_reason_t reason) {
    switch (reason) {
        case ESP_RST_POWERON:
            return "power-on";
        case ESP_RST_SW:
            return "software";
        case ESP_RST_PANIC:
            return "PANIC";
        case ESP_RST_INT_WDT:
            return "INTERRUPT WATCHDOG";
        case ESP_RST_TASK_WDT:
            return "TASK WATCHDOG";
        case ESP_RST_WDT:
            return "WATCHDOG";
        case ESP_RST_BROWNOUT:
            return "BROWNOUT";
        case ESP_RST_EXT:
            return "reset pin";
        case ESP_RST_USB:
            return "usb";
        default:
            return "other";
    }
}

uint32_t frames_received = 0;
uint32_t frames_dropped = 0;

#if CONFIG_OBDUCK_HUB_SECOND_CDC_LOG
// The diagnostics build has no product interface, but the product stack still loads the
// active configuration so the radio runs and its log can be watched. Its replies go nowhere.
class DiscardOutput final : public obduck::usb_transport::ByteOutput {
public:
    bool queue(const uint8_t* bytes, std::size_t length) override {
        (void)bytes;
        (void)length;
        return true;
    }
    void flush() override {}
};

DiscardOutput discard_output;
#endif

// No gate is fitted, so there is no sense input and no permission to transmit. Fitting the
// gate means reading its sense GPIO here, and the assertion makes that impossible to skip.
static_assert(!obduck_hub::board::TX_GATE_FITTED,
              "TX gate fitted: read its sense GPIO in read_gates() before modes 1 and 2 exist");

obduck::can::Gates read_gates() {
    obduck::can::Gates gates;
    gates.tx_gate_enabled = false;
    gates.unrestricted_permitted = false;
    return gates;
}

void write_to_slcan(void* context, const uint8_t* bytes, std::size_t length) {
    (void)context;
    // A line that does not fit is dropped whole. The tool sees a missing frame, not a
    // corrupted stream.
    obduck_hub::usb::slcan_queue(bytes, length);
}

void on_slcan_bytes(const uint8_t* bytes, std::size_t length) {
    xSemaphoreTake(session_lock, portMAX_DELAY);
    session->receive_bytes(bytes, length);
    obduck_hub::usb::slcan_flush();
    xSemaphoreGive(session_lock);
}

void can_rx_task(void* argument) {
    (void)argument;
    obduck::can_twai::ReceivedFrame item;
    while (true) {
        if (xQueueReceive(receive_queue, &item, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        xSemaphoreTake(session_lock, portMAX_DELAY);
        const uint32_t dropped = controller->take_dropped_count();
        if (dropped > 0) {
            frames_dropped = frames_dropped + dropped;
            session->note_receive_overrun();
        }
        // Drain what is already waiting under one lock and one flush. At 500 kbit/s a busy
        // bus delivers a frame every few hundred microseconds; a flush per frame would spend
        // the USB bandwidth on packet overhead.
        do {
            frames_received = frames_received + 1;
            session->deliver_frame(item.frame, item.timestamp_ms);
        } while (xQueueReceive(receive_queue, &item, 0) == pdTRUE);
        obduck_hub::usb::slcan_flush();
        xSemaphoreGive(session_lock);
    }
}

void status_task(void* argument) {
    (void)argument;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(STATUS_INTERVAL_MS));
        xSemaphoreTake(session_lock, portMAX_DELAY);
        const obduck::can::Gates gates = read_gates();
        if (bus->reconcile_gates(gates)) {
            ESP_LOGW(TAG, "TX gate disabled: CAN mode fell back to LISTEN_ONLY");
        }
        const obduck::can::Mode mode = bus->mode();
        const bool open = bus->is_open();
        const bool listen_only = bus->is_listen_only();
        const obduck::can::ControllerStatus status = bus->controller_status();
        const uint32_t received = frames_received;
        const uint32_t dropped = frames_dropped;
        const uint32_t refused = session->refused_transmit_count();
        xSemaphoreGive(session_lock);

        ESP_LOGI(TAG,
                 "can mode %s, tx gate %s, channel %s%s, rx %lu, dropped %lu, refused tx %lu, "
                 "errors%s%s%s%s, slcan host %s, last reset %s",
                 obduck::can::mode_name(mode), gates.tx_gate_enabled ? "enabled" : "disabled",
                 open ? "open" : "closed", open ? (listen_only ? " listen-only" : " normal") : "",
                 static_cast<unsigned long>(received), static_cast<unsigned long>(dropped),
                 static_cast<unsigned long>(refused), status.error_warning ? " warning" : "",
                 status.error_passive ? " passive" : "", status.bus_off ? " bus-off" : "",
                 (status.error_warning || status.error_passive || status.bus_off) ? "" : " none",
                 obduck_hub::usb::slcan_connected() ? "connected" : "absent",
                 reset_reason_name(last_reset_reason));
        obduck_hub::radio::log_status();
    }
}

uint16_t serial_from_mac() {
    uint8_t mac[6] = {};
    if (esp_read_mac(mac, ESP_MAC_BASE) != ESP_OK) {
        return 0;
    }
    return static_cast<uint16_t>((mac[4] << 8) | mac[5]);
}

// product_stack hands the active configuration to one handler; the radio and the Console's
// view each copy what they need from it.
void on_configuration(const obduck::product_stack::BootConfiguration& configuration, void* context) {
    obduck_hub::radio::on_configuration(configuration, context);
    obduck_hub::console::on_configuration(configuration, context);
}

}  // namespace

extern "C" void app_main(void) {
    // First thing, before USB or anything slower: drive the TX pin recessive. From reset to
    // here nothing in firmware holds it; from here on firmware does.
    obduck::can_twai::TwaiController::park_tx_pin(obduck_hub::board::CAN_TX_GPIO);
    last_reset_reason = esp_reset_reason();

    receive_queue = xQueueCreate(RECEIVE_QUEUE_DEPTH, sizeof(obduck::can_twai::ReceivedFrame));
    session_lock = xSemaphoreCreateMutex();
    if (receive_queue == nullptr || session_lock == nullptr) {
        ESP_LOGE(TAG, "out of memory at startup; CAN stays off");
        return;
    }

    obduck::can_twai::Pins pins;
    pins.tx_gpio = obduck_hub::board::CAN_TX_GPIO;
    pins.rx_gpio = obduck_hub::board::CAN_RX_GPIO;
    controller = new (controller_storage) obduck::can_twai::TwaiController(pins, receive_queue);
    bus = new (bus_storage) obduck::can::Bus(*controller);

    obduck::slcan::Identity identity;
    identity.hardware_version = SLCAN_HARDWARE_VERSION;
    identity.software_version = SLCAN_SOFTWARE_VERSION;
    identity.serial_number = serial_from_mac();
    session = new (session_storage) obduck::slcan::Session(*bus, identity, write_to_slcan, nullptr);

    // Before USB starts, because the task that answers requests must exist before the first
    // byte can arrive. It also hands the radio the active configuration. A failure here is
    // logged; SLCAN still starts.
    obduck::product_stack::Config product;
    product.device_kind = obduck::usb_protocol::DEVICE_ROLE_HUB;
    product.bundle_role = obduck_ctl_DeviceRole_DEVICE_ROLE_HUB;
    product.hardware = obduck_hub::board::HARDWARE_STRING;
    product.task_name = "hub_product";
    product.on_configuration = &on_configuration;
    product.status_source = &obduck_hub::radio::status_source();
    product.command_executor = &obduck_hub::console::command_executor();
#if CONFIG_OBDUCK_HUB_SECOND_CDC_LOG
    product.output = &discard_output;
#else
    product.output = &obduck_hub::usb::product_output();
#endif
    if (!obduck::product_stack::start(product)) {
        ESP_LOGE(TAG, "product protocol did not start");
    }

#if CONFIG_OBDUCK_HUB_SECOND_CDC_LOG
    // Diagnostics build: no product protocol, the second interface is the log.
    if (!obduck_hub::usb::start(on_slcan_bytes, nullptr, nullptr)) {
        ESP_LOGE(TAG, "USB did not start; no SLCAN interface");
        return;
    }
#else
    if (!obduck_hub::usb::start(on_slcan_bytes, &obduck::product_stack::received,
                                &obduck::product_stack::line_state)) {
        ESP_LOGE(TAG, "USB did not start; no SLCAN or product interface");
        return;
    }
#endif

    xTaskCreate(can_rx_task, "can_rx", 4096, nullptr, 6, nullptr);
    xTaskCreate(status_task, "hub_status", 4096, nullptr, 2, nullptr);

    ESP_LOGI(TAG, "OBDuck Hub - passive CAN capture over SLCAN, product protocol on the "
                  "second interface, simulated RT on the radio");
    ESP_LOGI(TAG, "can mode %s at power-on; tx gate %s; CAN TX GPIO%d, RX GPIO%d",
             obduck::can::mode_name(bus->mode()),
             obduck_hub::board::TX_GATE_FITTED ? "fitted" : "NOT FITTED, modes 1 and 2 refused",
             obduck_hub::board::CAN_TX_GPIO, obduck_hub::board::CAN_RX_GPIO);

    // Last: RT starts automatically once the safe startup above is done (D-049). It never
    // touches CAN, and a Hub with no valid configuration does not start the radio at all. The
    // Console's view of the same RT goes on first, so it sees the first acquisition.
    obduck_hub::console::attach(obduck_hub::radio::publisher());
    obduck_hub::radio::start();
}
