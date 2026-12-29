#include "gauge_radio.hpp"

#include "obduck/crypto/crypto.hpp"
#include "obduck/ctl_dispatch/client.hpp"
#include "obduck/ctl_dispatch/dispatcher.hpp"
#include "obduck/ctl_transport/ctl_transport.hpp"
#include "obduck/epoch_store/epoch_store.hpp"
#include "obduck/epoch_store_nvs/nvs_epoch_cell.hpp"
#include "obduck/gauge_link/gauge_link.hpp"
#include "obduck/link_espnow/link_espnow.hpp"
#include "obduck/radio_runner/radio_runner.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/rt_receiver/rt_receiver.hpp"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <new>

// Wi-Fi and lwIP must allocate from PSRAM first: the display's two partial buffers need the
// internal DMA RAM they would otherwise take (fw_gauge/README.md). A stale sdkconfig that
// overrode sdkconfig.defaults built a Gauge without it, so the build refuses it.
#if !defined(CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP) || !CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP
#error "CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP must be set; delete a stale sdkconfig so sdkconfig.defaults applies"
#endif
// Wi-Fi's static RX buffers are internal RAM, which the product build cannot spare at ESP-IDF's
// default of 16: the radio then fails to start (sdkconfig.defaults).
#if CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM > 6
#error "CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM must be at most 6; delete a stale sdkconfig so sdkconfig.defaults applies"
#endif

namespace obduck_gauge {
namespace radio {
namespace {

using namespace obduck;

const char* TAG = "gauge_radio";

// The epoch lives in NVS in a namespace of its own (D-045). The Gauge sends ctl, so its nonces
// must never repeat under its pair key either.
constexpr const char* NVS_NAMESPACE = "obduck_gauge";
constexpr const char* NVS_EPOCH_KEY = "ctl_epoch";

// The ctl transport's timers are 60 ms at the shortest; the runner also wakes on every frame.
constexpr uint32_t RADIO_TICK_MS = 10;
constexpr uint32_t RADIO_STACK_BYTES = 6144;
constexpr UBaseType_t RADIO_PRIORITY = 6;
// One stream each way to the Hub: the proving GetStatus out, and one request in.
constexpr std::size_t CTL_SLOTS = 2;

// What the foot of the screen shows: the first bytes of the hash, as hex.
constexpr std::size_t NOTICE_HASH_BYTES = 8;

enum class State : uint8_t {
    NOT_PROVISIONED = 0,
    DICTIONARY_REFUSED = 1,
    NVS_FAILED = 2,
    EPOCH_FAILED = 3,
    RADIO_FAILED = 4,
    RUNNING = 5
};

const char* state_name(State state) {
    switch (state) {
        case State::NOT_PROVISIONED: return "not provisioned, radio off";
        case State::DICTIONARY_REFUSED: return "provisioned dictionary refused, radio off";
        case State::NVS_FAILED: return "NVS unavailable, radio off";
        case State::EPOCH_FAILED: return "epoch not persisted, radio off";
        case State::RADIO_FAILED: return "ESP-NOW did not start, radio off";
        case State::RUNNING: return "running";
    }
    return "unknown";
}

bool g_provisioned = false;
gauge_link::ConfigStatus g_config_status = gauge_link::ConfigStatus::NOT_A_GAUGE;
gauge_link::RadioConfig g_config;
std::atomic<State> g_state{State::NOT_PROVISIONED};

// The provisioned dictionary, parsed at boot and bound only by the Hub's beacon (invariant 1).
gauge_ui::SignalDictionary g_dictionary;
bool g_dictionary_given = false;

uint32_t now_ms() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

link_espnow::EspNowLink g_link;
epoch_store_nvs::NvsEpochCell g_cell;
epoch_store::CellEpochStore g_epochs(g_cell);
wire::NonceSequencer g_sequencer;
radio_session::RadioSession g_session(g_link, g_sequencer);
rt_receiver::HubReceiver g_receiver(g_dictionary, &now_ms);

// Received frames as the link filed them into D-080's lanes; the runner takes them.
class EspNowSource final : public radio_runner::FrameSource {
public:
    bool take(link::Received& out) override {
        return g_link.take(out);
    }
};

EspNowSource g_source;
radio_runner::RadioRunner g_runner(g_session, g_source);

// ESP-NOW's own peer table, under the pairwise peer.
class EspNowPeers final : public radio_runner::NativePeers {
public:
    bool add_native_peer(const link::Address& mac, const uint8_t* lmk) override {
        // NativePeers replaces a peer already at this MAC; ESP-NOW refuses a second add.
        g_link.remove_peer(mac);
        return g_link.add_peer(mac, lmk) == ESP_OK;
    }

    void remove_native_peer(const link::Address& mac) override {
        g_link.remove_peer(mac);
    }
};

EspNowPeers g_native;

// The large ctl objects, in PSRAM when the board has it: internal RAM belongs to the display's
// DMA buffers and to Wi-Fi. Made once in start() and never freed.
ctl_transport::StreamSlot* g_slots = nullptr;
ctl_transport::CtlTransport* g_transport = nullptr;
ctl_dispatch::CtlDispatcher* g_dispatch = nullptr;
ctl_dispatch::CtlClient* g_client = nullptr;
gauge_link::HubJoin* g_join = nullptr;

// The radio task writes the receiver and the dictionary's binding; the renderer reads them.
SemaphoreHandle_t g_lock = nullptr;
StaticSemaphore_t g_lock_storage;
TaskHandle_t g_task = nullptr;
uint32_t g_resolved_generation = 0;

template <typename Type, typename... Args>
Type* make_large(Args&... args) {
    void* memory = heap_caps_malloc(sizeof(Type), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (memory == nullptr) {
        memory = heap_caps_malloc(sizeof(Type), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return memory == nullptr ? nullptr : new (memory) Type(args...);
}

uint32_t random_word(void*) {
    return esp_random();
}

void radio_task(void*) {
    g_link.set_receive_notify(xTaskGetCurrentTaskHandle());
    while (true) {
        // A received frame, or the tick.
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(RADIO_TICK_MS));
        xSemaphoreTake(g_lock, portMAX_DELAY);
        const uint64_t now_us = static_cast<uint64_t>(esp_timer_get_time());
        const uint32_t cut_short = g_runner.counters().cycles_cut_short;
        g_runner.run_once(now_us);
        // Installing the candidate derives its keys, which allocates inside mbedTLS: here,
        // between cycles, never inside a receive upcall.
        link::Address candidate = {};
        while (g_receiver.take_candidate(candidate)) {
            g_join->on_candidate(candidate, now_us);
        }
        g_join->poll(now_us);
        const bool more = g_runner.counters().cycles_cut_short != cut_short;
        xSemaphoreGive(g_lock);
        // A cycle takes at most eight frames; when it took eight, the next runs now.
        if (more) {
            xTaskNotifyGive(xTaskGetCurrentTaskHandle());
        }
    }
}

void hex(const uint8_t* bytes, std::size_t length, char* out) {
    static const char DIGITS[] = "0123456789abcdef";
    for (std::size_t index = 0; index < length; index = index + 1) {
        out[index * 2] = DIGITS[(bytes[index] >> 4) & 0x0Fu];
        out[(index * 2) + 1] = DIGITS[bytes[index] & 0x0Fu];
    }
    out[length * 2] = '\0';
}

}  // namespace

void on_configuration(const product_stack::BootConfiguration& configuration, void* context) {
    (void)context;
    g_provisioned = configuration.bundle != nullptr;
    if (!g_provisioned) {
        return;
    }
    g_config_status = gauge_link::radio_config_from_bundle(*configuration.bundle, g_dictionary, g_config);
    g_dictionary_given = g_config_status == gauge_link::ConfigStatus::OK;
}

bool start() {
    g_lock = xSemaphoreCreateMutexStatic(&g_lock_storage);
    if (!g_provisioned) {
        g_state.store(State::NOT_PROVISIONED);
        ESP_LOGW(TAG, "not provisioned: the radio stays off and nothing is shown. Provision this "
                      "Gauge over USB (fw_gauge/README.md)");
        return false;
    }
    if (!g_dictionary_given) {
        // Invariant 1: a dictionary this build cannot parse decodes nothing.
        g_state.store(State::DICTIONARY_REFUSED);
        ESP_LOGE(TAG, "the provisioned configuration gives no radio (%s, dictionary %s): the radio "
                      "stays off",
                 gauge_link::config_status_name(g_config_status),
                 gauge_ui::parse_status_name(g_config.parse_status));
        return false;
    }

    // NVS holds the epoch and Wi-Fi's calibration data. It is never erased here: erasing it
    // would restart the epoch and repeat nonces under the provisioned keys (D-045).
    const esp_err_t nvs = nvs_flash_init();
    if (nvs != ESP_OK) {
        g_state.store(State::NVS_FAILED);
        ESP_LOGE(TAG, "nvs_flash_init: %s; not erasing it, the radio stays off", esp_err_to_name(nvs));
        return false;
    }
    const esp_err_t cell = g_cell.open(NVS_NAMESPACE, NVS_EPOCH_KEY);
    const wire::SequencerStatus sequencer =
        cell == ESP_OK ? g_sequencer.begin_boot(g_epochs) : wire::SequencerStatus::LOAD_FAILED;
    if (sequencer != wire::SequencerStatus::OK) {
        g_state.store(State::EPOCH_FAILED);
        ESP_LOGE(TAG, "epoch: %s (nvs %s); the radio stays off", wire::sequencer_status_name(sequencer),
                 esp_err_to_name(cell));
        return false;
    }

    g_slots = static_cast<ctl_transport::StreamSlot*>(
        heap_caps_malloc(sizeof(ctl_transport::StreamSlot) * CTL_SLOTS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (g_slots != nullptr) {
        for (std::size_t index = 0; index < CTL_SLOTS; index = index + 1) {
            new (&g_slots[index]) ctl_transport::StreamSlot();
        }
        std::size_t slot_count = CTL_SLOTS;
        g_transport = make_large<ctl_transport::CtlTransport>(g_session, g_slots, slot_count);
    }
    g_dispatch = make_large<ctl_dispatch::CtlDispatcher>();
    g_client = make_large<ctl_dispatch::CtlClient>();
    if (g_transport == nullptr || g_dispatch == nullptr || g_client == nullptr) {
        g_state.store(State::RADIO_FAILED);
        ESP_LOGE(TAG, "out of memory for the ctl transport; the radio stays off");
        return false;
    }

    link_espnow::Config link_config;
    link_config.channel = g_config.channel;
    // D-080: received frames queue by plane, RT and beacons latest wins, ctl first in first out.
    link_config.lanes = radio_session::RECEIVE_LANES;
    link_config.lane_count = radio_session::RECEIVE_LANE_COUNT;
    link_config.classifier = &radio_session::lane_for;
    // The runner's task takes the frames; the link runs no delivery task of its own.
    link_config.own_delivery_task = false;
    const esp_err_t link = g_link.start(link_config);
    if (link != ESP_OK) {
        g_state.store(State::RADIO_FAILED);
        ESP_LOGE(TAG, "ESP-NOW: %s; the radio stays off", esp_err_to_name(link));
        return false;
    }
    if (!g_session.configure(g_config.session)) {
        g_state.store(State::RADIO_FAILED);
        ESP_LOGE(TAG, "radio session refused its configuration");
        return false;
    }

    g_transport->set_random(&random_word, nullptr);
    // A Gauge answers Echo and closes every command UNSUPPORTED: it is no command target.
    g_transport->set_responder(g_dispatch);
    g_runner.set_transport(g_transport);
    g_runner.set_receiver(&g_receiver);
    g_receiver.set_expectation(g_config.expectation);
    g_join = make_large<gauge_link::HubJoin>(g_session, g_native, *g_transport, *g_client, g_config);
    if (g_join == nullptr) {
        g_state.store(State::RADIO_FAILED);
        ESP_LOGE(TAG, "out of memory for the join; the radio stays off");
        return false;
    }

    if (xTaskCreate(radio_task, "gauge_radio", RADIO_STACK_BYTES, nullptr, RADIO_PRIORITY, &g_task) !=
        pdPASS) {
        g_state.store(State::RADIO_FAILED);
        ESP_LOGE(TAG, "could not start the radio task");
        return false;
    }
    g_state.store(State::RUNNING);
    ESP_LOGI(TAG, "listening on channel %u as logical address 0x%02x for the Hub's beacon, project "
                  "revision %lu, epoch %u",
             g_config.channel, g_config.session.own_address,
             static_cast<unsigned long>(g_config.project_revision), g_sequencer.epoch());
    return true;
}

void evaluate(gauge_ui::LayoutInterpreter& interpreter, gauge_ui::RenderPlan& plan) {
    if (g_lock == nullptr) {
        interpreter.evaluate(g_receiver.snapshot(), now_ms(), plan);
        return;
    }
    xSemaphoreTake(g_lock, portMAX_DELAY);
    // The clock is read under the lock, as the Bridge reads it. Read before, a frame the radio
    // task applied in between would be newer than `now`, and its age, now minus its arrival,
    // would wrap to a false NO SIGNAL.
    const uint32_t now = now_ms();
    if (g_receiver.binding_generation() != g_resolved_generation) {
        // Names resolve only against a bound dictionary, and the beacon is what binds it.
        g_resolved_generation = g_receiver.binding_generation();
        interpreter.set_dictionary(g_dictionary_given ? &g_dictionary : nullptr);
    }
    interpreter.evaluate(g_receiver.snapshot(), now, plan);
    xSemaphoreGive(g_lock);
}

void notice(char* out, std::size_t capacity) {
    if (capacity == 0) {
        return;
    }
    const State state = g_state.load();
    if (state == State::NOT_PROVISIONED) {
        std::snprintf(out, capacity, "WAITING FOR PROVISIONING");
        return;
    }
    if (!g_dictionary_given) {
        std::snprintf(out, capacity, "DICTIONARY REFUSED");
        return;
    }
    char hash[(2 * NOTICE_HASH_BYTES) + 1];
    hex(g_dictionary.identity().data(), NOTICE_HASH_BYTES, hash);
    const bool mismatch = g_lock != nullptr && g_receiver.binding() == rt_receiver::Binding::DICTIONARY_MISMATCH;
    if (mismatch) {
        // docs/14: out of sync with the Hub; reprovision rather than render.
        std::snprintf(out, capacity, "DICT %s OUT OF SYNC", hash);
    } else if (state != State::RUNNING) {
        std::snprintf(out, capacity, "DICT %s RADIO OFF", hash);
    } else {
        std::snprintf(out, capacity, "DICT %s", hash);
    }
}

void dictionary_id(char* out, std::size_t capacity) {
    if (capacity == 0) {
        return;
    }
    if (g_state.load() == State::NOT_PROVISIONED) {
        std::snprintf(out, capacity, "NOT PROVISIONED");
        return;
    }
    if (!g_dictionary_given) {
        std::snprintf(out, capacity, "REFUSED");
        return;
    }
    char hash[(2 * NOTICE_HASH_BYTES) + 1];
    hex(g_dictionary.identity().data(), NOTICE_HASH_BYTES, hash);
    std::snprintf(out, capacity, "%s", hash);
}

const char* screen_reason() {
    const State state = g_state.load();
    if (state == State::NOT_PROVISIONED) {
        return "NOT PROVISIONED";
    }
    if (!g_dictionary_given) {
        return "DICTIONARY REFUSED";
    }
    if (g_lock != nullptr && g_receiver.binding() == rt_receiver::Binding::DICTIONARY_MISMATCH) {
        return "OUT OF SYNC";
    }
    if (state != State::RUNNING) {
        return "RADIO OFF";
    }
    return nullptr;
}

void log_status() {
    const State state = g_state.load();
    if (!g_dictionary_given) {
        ESP_LOGI(TAG, "radio: %s", state_name(state));
        return;
    }
    char hash[(2 * crypto::SHA256_DIGEST_BYTES) + 1];
    hex(g_dictionary.identity().data(), crypto::SHA256_DIGEST_BYTES, hash);
    if (state != State::RUNNING) {
        ESP_LOGI(TAG, "radio: %s; dictionary '%s' %s", state_name(state), g_dictionary.name(), hash);
        return;
    }
    xSemaphoreTake(g_lock, portMAX_DELAY);
    const uint32_t now = now_ms();
    const rt_receiver::Binding binding = g_receiver.binding();
    const bool receiving = g_receiver.receiving(now);
    const rt_receiver::ReceiverCounters counters = g_receiver.counters();
    const gauge_link::JoinState join = g_join->state();
    const gauge_link::JoinCounters joins = g_join->counters();
    const link::Address hub = g_join->binding().has_verified_peer() ? g_join->binding().verified_mac()
                                                                    : g_receiver.hub_mac();
    const radio_session::Counters session = g_session.counters();
    const ctl_transport::TransportCounters ctl = g_transport->counters();
    const uint32_t hub_revision = g_receiver.hub_revision();
    xSemaphoreGive(g_lock);
    const link_espnow::Stats link = g_link.stats();
    ESP_LOGI(TAG,
             "radio: %s, %s, hub %s %02x:%02x:%02x:%02x:%02x:%02x revision %lu (own %lu); rt %lu, "
             "groups %lu, beacons %lu/%lu, ignored %lu; dropped unbound %lu, not hub %lu, out of "
             "order %lu; join: candidates %lu, installs %lu (refused %lu), get_status %lu (failed "
             "%lu, refused %lu); ctl sent %lu rtx %lu; refused %lu (bad tag %lu, replay %lu); link "
             "rx %lu, queue full %lu, rssi %ld; hub restarts %lu (other epoch %lu); task stack "
             "free %u of %lu B; dictionary %s",
             rt_receiver::binding_name(binding), receiving ? "receiving" : "nothing fresh",
             gauge_link::join_state_name(join), hub[0], hub[1], hub[2], hub[3], hub[4], hub[5],
             static_cast<unsigned long>(hub_revision),
             static_cast<unsigned long>(g_config.project_revision),
             static_cast<unsigned long>(counters.rt_frames),
             static_cast<unsigned long>(counters.groups_applied),
             static_cast<unsigned long>(counters.project_beacons),
             static_cast<unsigned long>(counters.status_beacons),
             static_cast<unsigned long>(counters.beacons_ignored),
             static_cast<unsigned long>(counters.dropped_unbound),
             static_cast<unsigned long>(counters.dropped_not_hub),
             static_cast<unsigned long>(counters.dropped_out_of_order),
             static_cast<unsigned long>(joins.candidates), static_cast<unsigned long>(joins.installs),
             static_cast<unsigned long>(joins.install_refusals),
             static_cast<unsigned long>(joins.get_status_sent),
             static_cast<unsigned long>(joins.get_status_failed),
             static_cast<unsigned long>(joins.proofs_refused),
             static_cast<unsigned long>(ctl.frames_sent), static_cast<unsigned long>(ctl.retransmissions),
             static_cast<unsigned long>(session.rejected_total()),
             static_cast<unsigned long>(session.rejected_for(radio_session::RejectReason::BAD_TAG)),
             static_cast<unsigned long>(session.rejected_for(radio_session::RejectReason::REPLAY)),
             static_cast<unsigned long>(link.rx_frames),
             static_cast<unsigned long>(link.rx_dropped_queue_full), static_cast<long>(link.rssi_last),
             static_cast<unsigned long>(counters.hub_restarts),
             static_cast<unsigned long>(counters.dropped_other_epoch),
             static_cast<unsigned>(uxTaskGetStackHighWaterMark(g_task)),
             static_cast<unsigned long>(RADIO_STACK_BYTES), hash);
}

}  // namespace radio
}  // namespace obduck_gauge
