// The protocol bench firmware (rollout/PROTOCOL-BENCH.md, MVP-PLAN.md step 4).
//
// TEST EQUIPMENT, NOT A PRODUCT. It runs the product's radio stack - radio_session over
// link_espnow, with the epoch persisted in NVS, the ctl transport above it and the radio
// runner owning both - on two boards, and reports what happens as lines on the
// USB-Serial-JTAG port. Every decision it makes about what to send and what a received frame
// should contain is bench_core's, which is host-tested; this file is the part that needs a
// board: the radio, NVS, the tasks, the USB console, the cycle counter and the heap.
//
// Role A, board 1: publishes RT at the commanded rate and shape, a ProjectBeacon and a
// StatusBeacon every second whether or not RT is streaming, and injects faults on command. It
// answers ctl as the Hub: GetStatus from its bench state, Echo, and every mutation refused.
// Role B, board 2: receives, validates every frame against what role A computed, tracks
// freshness per acquisition group, and streams one record per frame. It answers ctl Echo only,
// and broadcasts a hello every second so role A learns its MAC.
// Either role asks the other over ctl on the `ctl` commands (bench_core's CtlDriver).
//
// ONE TASK OWNS THE RADIO (rollout/execution/01-ctl-transport.md section 1.4). On each board
// the runner task alone touches the session, the transport and the peer table. It wakes when
// the link files a received frame (EspNowLink::set_receive_notify), when role A's RT timer
// fires, and every RUNNER_TICK_MS for the transport's timers; then it applies queued commands
// and runs one cycle: the driver opens what is due, RadioRunner::run_once() takes received
// frames, sends RT when due, and polls the transport. The command task reaches it through a
// queue, and what the runner prints goes through a ring to the output task, so it never waits
// on the USB port.
//
// It never touches the prov_* partitions (partitions.csv says how that is guaranteed), uses
// its own NVS namespace, and keys itself with the committed vectors' public test material.

#include "obduck/beacon/beacon.hpp"
#include "obduck/bench/bench.hpp"
#include "obduck/bench/command.hpp"
#include "obduck/bench/ctl_driver.hpp"
#include "obduck/bench/ctl_roles.hpp"
#include "obduck/bench/fault_link.hpp"
#include "obduck/bench/microbench.hpp"
#include "obduck/bench/records.hpp"
#include "obduck/bench/ring.hpp"
#include "obduck/bench/validator.hpp"
#include "obduck/bench/vector_corpus.hpp"
#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/ctl_dispatch/client.hpp"
#include "obduck/ctl_dispatch/dispatcher.hpp"
#include "obduck/ctl_transport/ctl_transport.hpp"
#include "obduck/epoch_store/epoch_store.hpp"
#include "obduck/epoch_store_nvs/nvs_epoch_cell.hpp"
#include "obduck/link_espnow/link_espnow.hpp"
#include "obduck/radio_runner/radio_runner.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/wire/nonce.hpp"

#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_app_desc.h"
#include "esp_cpu.h"
#include "esp_flash_partitions.h"
#include "esp_heap_caps.h"
#include "esp_heap_trace.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include <atomic>
#include <cstdio>
#include <cstring>

namespace {

using namespace obduck;
namespace corpus = obduck::bench::corpus;

const char* TAG = "bench";

#if CONFIG_OBDUCK_BENCH_ROLE_A
constexpr bool ROLE_A = true;
#else
constexpr bool ROLE_A = false;
#endif

constexpr const char* NVS_NAMESPACE = "obduck_bench";
constexpr const char* NVS_EPOCH_KEY = "epoch";
constexpr const char* NVS_RESET_KEY = "reset_next";

constexpr uint32_t CPU_MHZ = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ;

// The bench's tasks. The radio is on core 0 with Wi-Fi; the bench's own work is on core 1 so a
// cycle count is never taken on one core and read on the other.
constexpr BaseType_t BENCH_CORE = 1;
constexpr UBaseType_t RUNNER_PRIORITY = 12;
constexpr UBaseType_t TICK_PRIORITY = 11;
constexpr UBaseType_t COMMAND_PRIORITY = 3;
constexpr UBaseType_t OUTPUT_PRIORITY = 2;

constexpr uint32_t STAT_PERIOD_US = 1000000;
constexpr uint32_t TICK_PERIOD_MS = 5;

// The runner wakes at least this often when nothing else wakes it, for the transport's timers:
// the first retransmission is 60 ms out and the budget refills every 16.7 ms without RT. With
// CONFIG_FREERTOS_HZ at 1000 this is five ticks.
constexpr uint32_t RUNNER_TICK_MS = 5;

// Streams at once, both directions together: two each way with the one peer, the transport's
// bound (docs/14 section "Bounds"). About 2.2 KB each.
constexpr std::size_t CTL_SLOTS = 2 * ctl_transport::STREAMS_PER_PEER_PER_DIRECTION;

// What `ctl pmk bad` sets: not ESPNOW_PMK, and recognisably the bench's. D-079 asks what a
// mismatch does; the board run records it.
constexpr std::array<uint8_t, 16> BENCH_BAD_PMK = {
    {'O', 'B', 'D', 'u', 'c', 'k', '-', 'P', 'M', 'K', '-', 'b', 'a', 'd', 0x00, 0x00}};

// `ctl drop` draws from a seed fixed per role, so a lossy run's pattern of loss repeats for the
// same sequence of received frames.
constexpr uint64_t LOSS_SEED = ROLE_A ? 0xA0A0A0A0u : 0xB0B0B0B0u;

// Role B dwells this long on each channel during a sweep; role A sweeps for longer, so the
// whole of B's sweep falls inside A's. Start A's first.
constexpr uint32_t SWEEP_DWELL_MS = 7000;
constexpr uint32_t SWEEP_VISIT_MS = 60;
constexpr uint32_t SWEEP_PROBES_PER_VISIT = 5;
constexpr uint32_t SWEEP_PROBE_SPACING_MS = 8;
constexpr uint32_t SWEEP_FIRST_PROBE_MS = 12;
constexpr uint32_t SWEEP_A_TOTAL_MS = 13 * SWEEP_DWELL_MS + 15000;
constexpr uint8_t SWEEP_FIRST_CHANNEL = 1;
constexpr uint8_t SWEEP_LAST_CHANNEL = 13;

uint32_t cycle_clock() {
    return static_cast<uint32_t>(esp_cpu_get_cycle_count());
}

uint32_t ns(uint32_t cycles) {
    return bench::cycles_to_ns(cycles, CPU_MHZ);
}

const char* role_name() {
    return ROLE_A ? "A" : "B";
}

// ---------------------------------------------------------------------------------------
// Output. One writer, whole lines.
// ---------------------------------------------------------------------------------------

bench::SpscRing<bench::Record, 256> g_records;
SemaphoreHandle_t g_print_lock = nullptr;
StaticSemaphore_t g_print_lock_storage;

// Whole lines the runner task composed: mode, sweep, peer and ctl_cmd records. The runner
// never prints, because a host that stops reading the port stalls a write for up to 50 ms.
struct Notice {
    char text[bench::RECORD_LINE_BYTES] = {};
    std::size_t length = 0;
};

bench::SpscRing<Notice, 8> g_notices;

void print_line(const char* line, std::size_t length) {
    // One fwrite per line, under the stdio lock, so no log line lands inside a record.
    xSemaphoreTake(g_print_lock, portMAX_DELAY);
    fwrite(line, 1, length, stdout);
    fflush(stdout);
    xSemaphoreGive(g_print_lock);
}

void print_builder(bench::LineBuilder& builder, char* line) {
    // A line that did not fit is never cut silently: finish() ends it with `truncated=1`.
    const std::size_t length = builder.finish();
    print_line(line, length);
}

// The runner task's lines. A full ring loses one and counts it; stat prints the count as
// notice_drop.
void push_notice(Notice& notice, bench::LineBuilder& builder) {
    notice.length = builder.finish();
    g_notices.push(notice);
}

// Role B's validator pushes from the runner and the tick task, each holding this lock, which
// therefore serializes every producer of g_records on that board: the ring takes one at a time.
SemaphoreHandle_t g_validator_lock = nullptr;
StaticSemaphore_t g_validator_lock_storage;

struct RingSink : public bench::RecordSink {
    void emit(const bench::Record& record) override {
        g_records.push(record);
    }
};

RingSink g_sink;

// The ctl driver's records come from the runner task while role B's tick task may be pushing a
// stale record, so they take the lock that makes the ring's producers one at a time.
struct LockedRingSink : public bench::RecordSink {
    void emit(const bench::Record& record) override {
        xSemaphoreTake(g_validator_lock, portMAX_DELAY);
        g_records.push(record);
        xSemaphoreGive(g_validator_lock);
    }
};

LockedRingSink g_ctl_sink;

// ---------------------------------------------------------------------------------------
// The radio stack: the product's components, assembled as a product would.
// ---------------------------------------------------------------------------------------

link_espnow::EspNowLink g_radio;
bench::FaultLink g_faulty(g_radio);
epoch_store_nvs::NvsEpochCell g_cell;
epoch_store::CellEpochStore g_store(g_cell);
wire::NonceSequencer g_sequencer;
radio_session::RadioSession g_session(g_faulty, g_sequencer);

// Received frames as the link filed them into D-080's lanes; the runner takes them.
class EspNowSource final : public radio_runner::FrameSource {
public:
    bool take(link::Received& out) override {
        return g_radio.take(out);
    }
};

EspNowSource g_espnow_source;
// `ctl drop`: received ctl frames lost before the session sees them.
bench::CtlLossSource g_lossy(g_espnow_source, LOSS_SEED);
// Installs itself as the session's receiver: every upcall passes through it.
radio_runner::RadioRunner g_runner(g_session, g_lossy);

ctl_transport::StreamSlot g_slots[CTL_SLOTS];
ctl_transport::CtlTransport g_ctl(g_session, g_slots, CTL_SLOTS);

// Role A answers as the Hub; its CommandTarget's boot nonce is the one its StatusBeacon
// carries, IDENTITY_STATUS_BOOT_NONCE, so a beacon and a GetStatus name the same boot.
// Role B answers Echo and closes anything else UNSUPPORTED. One dispatcher per image, chosen
// at build time like the role: each holds about 3.3 KB of decoded messages.
boot_identity::CommandTarget g_target;
bench::BenchStatus g_status;
#if CONFIG_OBDUCK_BENCH_ROLE_A
ctl_dispatch::CtlDispatcher g_dispatch(g_target, g_status);
#else
ctl_dispatch::CtlDispatcher g_dispatch;
#endif

ctl_dispatch::CtlClient g_client;
bench::CtlDriver g_driver(g_ctl, g_client, g_ctl_sink);

// The native ESP-NOW peer table and PMK under the pairwise peer.
class EspNowPeers final : public bench::NativeRadio {
public:
    bool add_native_peer(const link::Address& mac, const uint8_t* lmk) override {
        // NativePeers replaces a peer already at this MAC; ESP-NOW refuses a second add.
        g_radio.remove_peer(mac);
        return g_radio.add_peer(mac, lmk) == ESP_OK;
    }

    void remove_native_peer(const link::Address& mac) override {
        g_radio.remove_peer(mac);
    }

    bool set_standard_pmk(bool standard) override {
        return g_radio.set_pmk(standard ? link_espnow::ESPNOW_PMK : BENCH_BAD_PMK) == ESP_OK;
    }
};

EspNowPeers g_native;

template <std::size_t N>
std::array<uint8_t, N> to_array(const uint8_t (&bytes)[N]) {
    std::array<uint8_t, N> out = {};
    std::memcpy(out.data(), bytes, N);
    return out;
}

constexpr uint8_t PEER_ADDRESS = ROLE_A ? bench::ADDRESS_B : bench::ADDRESS_A;

// The other board, keyed from the corpus' public pair root. Its MAC is learned: role B's hello
// for role A, role A's ProjectBeacon for role B (MacLearner).
bench::PeerKeys g_peer(g_session, g_native, PEER_ADDRESS,
                       ROLE_A ? to_array(corpus::IDENTITY_PEER_DEVICE_ID)
                              : to_array(corpus::IDENTITY_HUB_DEVICE_ID),
                       to_array(corpus::IDENTITY_PAIR_ROOT));
bench::MacLearner g_learner(PEER_ADDRESS);

// The runner's clock for this cycle, for role B's receiver, which hands ctl frames to the
// transport itself.
uint64_t g_cycle_now_us = 0;

// Role A's stand-in for another project: same logical source as the Hub, another key, its
// own sequence at a much higher epoch. It must never install a receive handler over the real
// session's, so it reaches the radio through a link that only sends.
class SendOnlyLink final : public link::Link {
public:
    explicit SendOnlyLink(link::Link& inner) : inner_(inner) {
    }
    const link::Address& local_address() const override {
        return inner_.local_address();
    }
    link::Status send(const link::Address& destination, const uint8_t* payload,
                      std::size_t length) override {
        return inner_.send(destination, payload, length);
    }
    void set_receive_handler(link::ReceiveHandler, void*) override {
    }

private:
    link::Link& inner_;
};

class RamEpochStore : public wire::EpochStore {
public:
    wire::EpochLoad load_epoch(uint16_t& epoch_out) override {
        epoch_out = epoch_;
        return wire::EpochLoad::FOUND;
    }
    bool store_epoch(uint16_t epoch) override {
        epoch_ = epoch;
        return true;
    }

private:
    uint16_t epoch_ = 5000;
};

SendOnlyLink g_foreign_link(g_faulty);
RamEpochStore g_foreign_store;
wire::NonceSequencer g_foreign_sequencer;
radio_session::RadioSession g_foreign(g_foreign_link, g_foreign_sequencer);

radio_session::SessionConfig session_config() {
    radio_session::SessionConfig config;
    config.own_address = ROLE_A ? bench::ADDRESS_A : bench::ADDRESS_B;
    config.project_id = to_array(corpus::IDENTITY_PROJECT_ID);
    config.own_device_id = ROLE_A ? to_array(corpus::IDENTITY_HUB_DEVICE_ID)
                                  : to_array(corpus::IDENTITY_PEER_DEVICE_ID);
    config.broadcast_key = to_array(corpus::IDENTITY_BROADCAST_KEY);
    return config;
}

bench::CtlDriverConfig driver_config() {
    bench::CtlDriverConfig config;
    config.own_device_id = session_config().own_device_id;
    config.peer_address = PEER_ADDRESS;
    config.expected_project_id = to_array(corpus::IDENTITY_PROJECT_ID);
    config.expected_hub_device_id = to_array(corpus::IDENTITY_HUB_DEVICE_ID);
    config.expected_boot_nonce = to_array(corpus::IDENTITY_STATUS_BOOT_NONCE);
    // A random start, so a restarted board does not reuse the request IDs of its last boot.
    config.first_request_id = esp_random();
    return config;
}

uint32_t transport_random(void*) {
    return esp_random();
}

beacon::ProjectExpectation project_expectation() {
    beacon::ProjectExpectation expectation;
    expectation.project_id = to_array(corpus::IDENTITY_PROJECT_ID);
    expectation.hub_device_id = to_array(corpus::IDENTITY_HUB_DEVICE_ID);
    expectation.project_revision = corpus::IDENTITY_PROJECT_REVISION;
    expectation.signal_dictionary_sha256 = to_array(corpus::IDENTITY_DICTIONARY_SHA256);
    expectation.espnow_channel = corpus::IDENTITY_CHANNEL;
    return expectation;
}

// The committed vector beacons are what role A sends; role B compares against them.
beacon::ProjectBeacon reference_project_beacon() {
    const corpus::BeaconCase& item = corpus::BEACON_CASES[0];
    beacon::ProjectBeacon body;
    beacon::decode_project_beacon(item.body.data, item.body.length, body);
    return body;
}

beacon::StatusBeacon reference_status_beacon() {
    const corpus::BeaconCase& item = corpus::BEACON_CASES[1];
    beacon::StatusBeacon body;
    beacon::decode_status_beacon(item.body.data, item.body.length, body);
    return body;
}

// ---------------------------------------------------------------------------------------
// Commands reach the task that owns the state they change through this queue.
// ---------------------------------------------------------------------------------------

QueueHandle_t g_commands = nullptr;
StaticQueue_t g_commands_storage;
uint8_t g_commands_buffer[8 * sizeof(bench::Command)];

TaskHandle_t g_runner_task = nullptr;
TaskHandle_t g_tick_task = nullptr;
TaskHandle_t g_command_task = nullptr;
TaskHandle_t g_output_task = nullptr;

uint32_t stack_free(TaskHandle_t task) {
    return task == nullptr ? 0 : static_cast<uint32_t>(uxTaskGetStackHighWaterMark(task)) * sizeof(StackType_t);
}

void add_heap(bench::LineBuilder& line) {
    multi_heap_info_t info = {};
    heap_caps_get_info(&info, MALLOC_CAP_DEFAULT);
    line.add_unsigned("heap_free", info.total_free_bytes)
        .add_unsigned("heap_min", info.minimum_free_bytes)
        .add_unsigned("heap_blocks", info.allocated_blocks)
        .add_unsigned("heap_largest", info.largest_free_block);
}

// ---------------------------------------------------------------------------------------
// Role A
// ---------------------------------------------------------------------------------------

struct PublisherState {
    uint32_t rate_hz = 60;
    bench::Shape shape = bench::Shape::TELEMETRY;
    bool streaming = true;
    bool foreign = false;
    uint32_t foreign_every = bench::DEFAULT_FAULT_EVERY;
    uint32_t foreign_sent = 0;
    uint32_t state_revision = 0;
    uint32_t frame_index = 0;
    uint32_t ticks = 0;
};

PublisherState g_publisher;
esp_timer_handle_t g_rt_timer = nullptr;
beacon::BeaconScheduler g_beacons;
uint8_t g_body[wire::MAX_PLAINTEXT_BYTES];
// Set by the RT timer, taken by the runner: one RT frame is due.
std::atomic<bool> g_rt_due{false};

void rt_timer_fired(void*) {
    g_rt_due.store(true);
    xTaskNotifyGive(g_runner_task);
}

void restart_rt_timer() {
    esp_timer_stop(g_rt_timer);
    esp_timer_start_periodic(g_rt_timer, 1000000u / g_publisher.rate_hz);
}

void push_tx_record(uint8_t plane, radio_session::SendStatus status) {
    bench::Record record;
    record.kind = bench::RecordKind::TX;
    record.time_us = esp_timer_get_time();
    record.plane = plane;
    record.epoch = g_sequencer.epoch();
    record.counter = g_sequencer.next_counter() - 1;
    record.frame_bytes = static_cast<uint16_t>(g_session.last_frame_bytes());
    const radio_session::TxTiming& timing = g_session.last_tx_timing();
    record.stage_ns[0] = ns(timing.encode_cycles);
    record.stage_ns[1] = ns(timing.protect_cycles);
    record.stage_ns[2] = ns(timing.link_cycles);
    record.code = static_cast<uint8_t>(status);
    g_records.push(record);
}

beacon::StatusBeacon current_status_beacon() {
    beacon::StatusBeacon status = reference_status_beacon();
    // The live fields; the rest stay the committed vector's so role B can compare them.
    status.status_flags = g_publisher.streaming ? beacon::STATUS_FLAG_STREAMING : 0;
    status.state_revision = status.state_revision + g_publisher.state_revision;
    return status;
}

// GetStatus reports what the StatusBeacon does: the streaming flag and a state_revision that
// only a `stream on|off` moves.
void update_status_provider() {
    g_status.set_streaming(g_publisher.streaming);
    g_status.set_state_revision(current_status_beacon().state_revision);
}

void send_beacons_due(uint64_t now_ms) {
    if (g_beacons.due_project_beacon(now_ms)) {
        const radio_session::SendStatus status = g_session.send_project_beacon(reference_project_beacon());
        push_tx_record(static_cast<uint8_t>(wire::Plane::BEACON), status);
    }
    if (g_beacons.due_status_beacon(now_ms)) {
        const radio_session::SendStatus status = g_session.send_status_beacon(current_status_beacon());
        push_tx_record(static_cast<uint8_t>(wire::Plane::BEACON), status);
    }
}

void notice_mode() {
    Notice notice;
    bench::LineBuilder builder(notice.text, sizeof(notice.text), "mode");
    builder.add("t", esp_timer_get_time())
        .add_unsigned("rate", g_publisher.rate_hz)
        .add_text("shape", bench::shape_name(g_publisher.shape))
        .add_unsigned("stream", g_publisher.streaming ? 1 : 0)
        .add_text("fault", bench::fault_mode_name(g_faulty.mode()))
        .add_unsigned("every", g_faulty.every())
        .add_unsigned("foreign", g_publisher.foreign ? 1 : 0);
    push_notice(notice, builder);
}

// Runs on the runner task, which owns the session; nothing else is received or sent while it
// hops, and the ctl transport's open streams end by their deadlines when it returns.
void run_sweep_a() {
    // RT and beacons pause: they would otherwise go out on whichever channel is current.
    esp_timer_stop(g_rt_timer);
    uint32_t sequences[SWEEP_LAST_CHANNEL + 1] = {};
    const int64_t started = esp_timer_get_time();
    while ((esp_timer_get_time() - started) / 1000 < SWEEP_A_TOTAL_MS) {
        for (uint8_t channel = SWEEP_FIRST_CHANNEL; channel <= SWEEP_LAST_CHANNEL; channel = channel + 1) {
            const int64_t visit = esp_timer_get_time();
            g_radio.set_channel(channel);
            vTaskDelay(pdMS_TO_TICKS(SWEEP_FIRST_PROBE_MS));
            for (uint32_t probe = 0; probe < SWEEP_PROBES_PER_VISIT; probe = probe + 1) {
                bench::BuiltFrame frame;
                bench::build_probe(channel, sequences[channel], static_cast<uint64_t>(esp_timer_get_time()), frame);
                sequences[channel] = sequences[channel] + 1;
                g_session.send_rt(frame.header, frame.groups, frame.group_count);
                vTaskDelay(pdMS_TO_TICKS(SWEEP_PROBE_SPACING_MS));
            }
            const int64_t spent_ms = (esp_timer_get_time() - visit) / 1000;
            if (spent_ms < SWEEP_VISIT_MS) {
                vTaskDelay(pdMS_TO_TICKS(SWEEP_VISIT_MS - spent_ms));
            }
        }
    }
    g_radio.set_channel(corpus::IDENTITY_CHANNEL);

    Notice notice;
    bench::LineBuilder builder(notice.text, sizeof(notice.text), "sweep");
    builder.add("t", esp_timer_get_time()).add_text("role", "A").add_unsigned("ms", SWEEP_A_TOTAL_MS);
    uint32_t total = 0;
    for (uint8_t channel = SWEEP_FIRST_CHANNEL; channel <= SWEEP_LAST_CHANNEL; channel = channel + 1) {
        total = total + sequences[channel];
    }
    builder.add_unsigned("probes", total).add_unsigned("channel", corpus::IDENTITY_CHANNEL);
    push_notice(notice, builder);

    g_beacons.on_project_active(static_cast<uint64_t>(esp_timer_get_time() / 1000));
    restart_rt_timer();
}

void apply_command_a(const bench::Command& command) {
    const uint64_t now_ms = static_cast<uint64_t>(esp_timer_get_time() / 1000);
    switch (command.kind) {
        case bench::CommandKind::RATE:
            g_publisher.rate_hz = command.number;
            restart_rt_timer();
            break;
        case bench::CommandKind::SHAPE:
            g_publisher.shape = command.shape;
            g_publisher.frame_index = 0;
            break;
        case bench::CommandKind::STREAM:
            if (g_publisher.streaming != command.enabled) {
                g_publisher.streaming = command.enabled;
                g_publisher.state_revision = g_publisher.state_revision + 1;
                update_status_provider();
                // A visible state change: one immediate StatusBeacon, rate-limited.
                g_beacons.on_state_change(now_ms);
            }
            break;
        case bench::CommandKind::FAULT:
            g_publisher.foreign = command.foreign;
            g_publisher.foreign_every = command.number;
            g_faulty.set_mode(bench::FaultMode::NONE, 1);
            if (command.fault == bench::FaultMode::STALE) {
                // Capture the next frame, then advance the epoch as a reboot would, so the
                // captured frame is from an older epoch from now on.
                g_faulty.arm_stale_capture();
                bench::BuiltFrame frame;
                bench::build_frame(g_publisher.shape, static_cast<uint64_t>(esp_timer_get_time()),
                                   g_publisher.frame_index, frame);
                g_session.send_rt(frame.header, frame.groups, frame.group_count);
                g_publisher.frame_index = g_publisher.frame_index + 1;
                const wire::SequencerStatus status = g_sequencer.begin_boot(g_store);
                ESP_LOGI(TAG, "stale fault: epoch advanced to %u (%s)", g_sequencer.epoch(),
                         wire::sequencer_status_name(status));
            }
            // Only now, so the frame captured above went out cleanly.
            g_faulty.set_mode(command.fault, command.number);
            break;
        case bench::CommandKind::SWEEP:
            run_sweep_a();
            break;
        default:
            break;
    }
    notice_mode();
}

// Role A's RT duty, for the runner: one RT frame per timer tick while streaming, the foreign
// fault's frames on its ticks, and the beacons whenever they are due.
class PublisherA final : public radio_runner::Publisher {
public:
    bool publish_due(uint64_t now_us) override {
        bool rt_left = false;
        if (g_rt_due.exchange(false)) {
            g_publisher.ticks = g_publisher.ticks + 1;
            if (g_publisher.streaming) {
                bench::BuiltFrame frame;
                bench::build_frame(g_publisher.shape, now_us, g_publisher.frame_index, frame);
                g_publisher.frame_index = g_publisher.frame_index + 1;
                radio_session::SendStatus status;
                if (frame.trailing_bytes == 0) {
                    status = g_session.send_rt(frame.header, frame.groups, frame.group_count);
                } else {
                    std::size_t length = 0;
                    bench::encode_frame(frame, g_body, sizeof(g_body), length);
                    status = g_session.send_rt_body(g_body, length);
                }
                push_tx_record(static_cast<uint8_t>(wire::Plane::RT), status);
                rt_left = (status == radio_session::SendStatus::OK);
            }

            if (g_publisher.foreign && g_publisher.ticks % g_publisher.foreign_every == 0) {
                bench::BuiltFrame frame;
                bench::build_frame(bench::Shape::SIXTEEN, now_us, 0, frame);
                g_foreign.send_rt(frame.header, frame.groups, frame.group_count);
                g_publisher.foreign_sent = g_publisher.foreign_sent + 1;
                if (g_publisher.foreign_sent % 10 == 0) {
                    beacon::ProjectBeacon foreign_beacon = reference_project_beacon();
                    foreign_beacon.project_id[0] = static_cast<uint8_t>(foreign_beacon.project_id[0] ^ 0xff);
                    g_foreign.send_project_beacon(foreign_beacon);
                }
            }
        }
        send_beacons_due(now_us / 1000);
        return rt_left;
    }
};

PublisherA g_publisher_a;

// Role A receives only to learn role B's MAC from its hello.
class ReceiverA final : public radio_session::Receiver {
public:
    void on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) override {
        g_learner.on_rt(meta, body);
    }
};

ReceiverA g_receiver_a;

// ---------------------------------------------------------------------------------------
// Role B
// ---------------------------------------------------------------------------------------

bench::Validator g_validator(g_sink, project_expectation());

// Arrival time and RSSI come from the runner, which took the frame from its lane: with no
// delivery task of its own the link never sets current_rx_time_us() or current_rx_rssi().
class BenchReceiver : public radio_session::Receiver {
public:
    void on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) override {
        xSemaphoreTake(g_validator_lock, portMAX_DELAY);
        g_validator.on_rt(g_runner.current_arrival_us(), g_runner.current_rssi(), meta, body);
        xSemaphoreGive(g_validator_lock);
    }
    void on_project_beacon(const radio_session::RxMeta& meta, const beacon::ProjectBeacon& body) override {
        xSemaphoreTake(g_validator_lock, portMAX_DELAY);
        g_validator.on_project_beacon(g_runner.current_arrival_us(), g_runner.current_rssi(), meta, body);
        xSemaphoreGive(g_validator_lock);
        g_learner.on_project_beacon(meta);
    }
    void on_status_beacon(const radio_session::RxMeta& meta, const beacon::StatusBeacon& body) override {
        xSemaphoreTake(g_validator_lock, portMAX_DELAY);
        g_validator.on_status_beacon(g_runner.current_arrival_us(), g_runner.current_rssi(), meta, body);
        xSemaphoreGive(g_validator_lock);
    }
    void on_reject(const radio_session::RejectInfo& info) override {
        xSemaphoreTake(g_validator_lock, portMAX_DELAY);
        g_validator.on_reject(g_runner.current_arrival_us(), info);
        xSemaphoreGive(g_validator_lock);
    }
    // Role B's runner has no transport of its own, so its ctl frames come here. Role A's spend
    // counters from the sequence the validator tracks; handed straight to the transport they
    // would each count as a lost frame. The transport then gets the frame, on the runner's
    // clock, exactly as RadioRunner would hand it.
    void on_ctl(const radio_session::RxMeta& meta, const radio_session::Peer& peer, const uint8_t* body,
                std::size_t length) override {
        xSemaphoreTake(g_validator_lock, portMAX_DELAY);
        g_validator.on_ctl(meta);
        xSemaphoreGive(g_validator_lock);
        g_ctl.on_frame(meta, peer, body, length, g_cycle_now_us);
    }
};

BenchReceiver g_receiver;

// Role B's only transmission besides ctl: the hello role A learns its MAC from. Not the RT
// stream, so the transport's budget keeps refilling on its own clock.
class HelloPublisher final : public radio_runner::Publisher {
public:
    bool publish_due(uint64_t now_us) override {
        if (now_us >= next_hello_us_) {
            next_hello_us_ = now_us + bench::HELLO_PERIOD_US;
            bench::BuiltFrame hello;
            bench::build_hello(now_us, hello);
            g_session.send_rt(hello.header, hello.groups, hello.group_count);
        }
        return false;
    }

private:
    uint64_t next_hello_us_ = 0;
};

HelloPublisher g_hello;

void tick_task(void*) {
    TickType_t wake = xTaskGetTickCount();
    while (true) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(TICK_PERIOD_MS));
        xSemaphoreTake(g_validator_lock, portMAX_DELAY);
        g_validator.tick(esp_timer_get_time());
        xSemaphoreGive(g_validator_lock);
    }
}

// Runs on the command task: it moves the channel and waits, and the runner keeps receiving.
void run_sweep_b() {
    for (uint8_t channel = SWEEP_FIRST_CHANNEL; channel <= SWEEP_LAST_CHANNEL; channel = channel + 1) {
        g_radio.set_channel(channel);
        xSemaphoreTake(g_validator_lock, portMAX_DELAY);
        g_validator.begin_channel(channel);
        xSemaphoreGive(g_validator_lock);

        vTaskDelay(pdMS_TO_TICKS(SWEEP_DWELL_MS));

        xSemaphoreTake(g_validator_lock, portMAX_DELAY);
        const bench::ChannelTally tally = g_validator.begin_channel(0);
        xSemaphoreGive(g_validator_lock);

        char line[bench::RECORD_LINE_BYTES];
        bench::LineBuilder builder(line, sizeof(line), "sweep");
        builder.add("t", esp_timer_get_time())
            .add_text("role", "B")
            .add_unsigned("ch", channel)
            .add_unsigned("dwell_ms", SWEEP_DWELL_MS)
            .add_unsigned("rx", tally.received)
            .add_unsigned("expected", tally.expected())
            .add_unsigned("other_ch", tally.other_channel);
        if (tally.received > 0) {
            builder.add("rssi_min", tally.rssi_min)
                .add("rssi_max", tally.rssi_max)
                .add_fixed("rssi_avg", tally.rssi_sum, tally.received, 1);
        }
        builder.add("noise", g_radio.stats().noise_floor_last);
        print_builder(builder, line);
    }
    g_radio.set_channel(corpus::IDENTITY_CHANNEL);
}

// ---------------------------------------------------------------------------------------
// Both roles: the runner task, the ctl commands and the peer
// ---------------------------------------------------------------------------------------

bool is_ctl_command(bench::CommandKind kind) {
    switch (kind) {
        case bench::CommandKind::CTL_STATUS:
        case bench::CommandKind::CTL_ECHO:
        case bench::CommandKind::CTL_MUTATE:
        case bench::CommandKind::CTL_LMK:
        case bench::CommandKind::CTL_PMK:
        case bench::CommandKind::CTL_UNPEER:
        case bench::CommandKind::CTL_DROP:
            return true;
        default:
            return false;
    }
}

// What a ctl command did: `ctl_cmd t role what result keys drop peer`.
void notice_ctl_command(const char* what, const char* result) {
    Notice notice;
    bench::LineBuilder builder(notice.text, sizeof(notice.text), "ctl_cmd");
    builder.add("t", esp_timer_get_time())
        .add_text("role", role_name())
        .add_text("what", what)
        .add_text("result", result)
        .add_text("keys", bench::keys_label_name(g_peer.label()))
        .add_unsigned("drop", g_lossy.drop_ppm())
        .add_unsigned("peer", g_peer.installed() ? 1 : 0);
    push_notice(notice, builder);
}

void start_run(const char* what, const bench::Command& command, uint64_t now_us) {
    // Without the other board's MAC there is no pairwise peer, and every request would be
    // refused before it opened: say so rather than start a run that prints nothing.
    if (!g_peer.installed()) {
        notice_ctl_command(what, "NO_PEER");
        return;
    }
    bench::StartStatus status = bench::StartStatus::INVALID_ARGUMENT;
    if (command.kind == bench::CommandKind::CTL_STATUS) {
        status = g_driver.start_status(command.number, command.second, now_us);
    } else if (command.kind == bench::CommandKind::CTL_ECHO) {
        status = g_driver.start_echo(command.number, command.second, now_us);
    } else {
        status = g_driver.start_mutate(now_us);
    }
    notice_ctl_command(what, bench::start_status_name(status));
}

void apply_ctl_command(const bench::Command& command, uint64_t now_us) {
    switch (command.kind) {
        case bench::CommandKind::CTL_STATUS:
            start_run("status", command, now_us);
            break;
        case bench::CommandKind::CTL_ECHO:
            start_run("echo", command, now_us);
            break;
        case bench::CommandKind::CTL_MUTATE:
            start_run("mutate", command, now_us);
            break;
        case bench::CommandKind::CTL_DROP:
            g_lossy.set_drop_ppm(command.number);
            g_driver.set_drop_ppm(g_lossy.drop_ppm());
            notice_ctl_command("drop", "OK");
            break;
        case bench::CommandKind::CTL_LMK:
            notice_ctl_command("lmk", g_peer.set_lmk(command.enabled) ? "OK" : "REFUSED");
            break;
        case bench::CommandKind::CTL_PMK:
            notice_ctl_command("pmk", g_peer.set_pmk(command.enabled) ? "OK" : "REFUSED");
            break;
        case bench::CommandKind::CTL_UNPEER:
            notice_ctl_command("unpeer", g_peer.unpeer() ? "OK" : "REFUSED");
            break;
        default:
            break;
    }
}

// The MAC a hello or beacon gave. The first installs the pairwise peer, a new one replaces it,
// and only those print a `peer` record; hearing the same MAC again does nothing.
void learn_peer(const link::Address& mac) {
    const bool was_installed = g_peer.installed();
    if (was_installed && g_peer.mac() == mac) {
        return;
    }
    const radio_runner::InstallStatus status =
        g_peer.learn(mac, static_cast<uint64_t>(esp_timer_get_time()));
    Notice notice;
    bench::LineBuilder builder(notice.text, sizeof(notice.text), "peer");
    builder.add("t", esp_timer_get_time())
        .add_text("role", role_name())
        .add_unsigned("addr", PEER_ADDRESS)
        .add_hex("mac", mac.data(), mac.size())
        .add_text("result", radio_runner::install_status_name(status))
        .add_unsigned("replaced", was_installed ? 1 : 0)
        .add_text("keys", bench::keys_label_name(g_peer.label()));
    push_notice(notice, builder);
}

void runner_task(void*) {
    // Before anything can notify it: the RT timer and the link's receive filing.
    g_runner_task = xTaskGetCurrentTaskHandle();
    g_radio.set_receive_notify(g_runner_task);
    if (ROLE_A) {
        g_beacons.on_project_active(static_cast<uint64_t>(esp_timer_get_time() / 1000));
        g_beacons.on_boot_identity_ready(static_cast<uint64_t>(esp_timer_get_time() / 1000));
        restart_rt_timer();
        notice_mode();
    }

    while (true) {
        // A received frame, the RT timer, or the tick.
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(RUNNER_TICK_MS));

        bench::Command command;
        while (xQueueReceive(g_commands, &command, 0) == pdTRUE) {
            if (is_ctl_command(command.kind)) {
                apply_ctl_command(command, static_cast<uint64_t>(esp_timer_get_time()));
            } else if (ROLE_A) {
                apply_command_a(command);
            }
        }

        const uint64_t now_us = static_cast<uint64_t>(esp_timer_get_time());
        g_cycle_now_us = now_us;
        if (ROLE_A) {
            g_status.set_uptime_us(now_us);
        }
        // The labels a stream's records carry are those in force as it opens.
        g_driver.set_keys(g_peer.label());
        g_driver.poll(now_us);
        // Received frames, then RT when due, then the transport (role A's runner polls it;
        // role B has no RT, and polls it here, after the frames, in the same place).
        const uint32_t cut_short = g_runner.counters().cycles_cut_short;
        g_runner.run_once(now_us);
        if (!ROLE_A) {
            g_ctl.poll(now_us);
        }
        // A cycle takes at most eight frames, so RT is never late behind a flood; when it took
        // eight, the next cycle runs now rather than at the tick.
        if (g_runner.counters().cycles_cut_short != cut_short) {
            xTaskNotifyGive(g_runner_task);
        }

        link::Address heard = {};
        if (g_learner.take(heard)) {
            learn_peer(heard);
        }
    }
}

// What the ctl transport, the link and the lanes report while ctl runs beside RT
// (rollout/execution/01-ctl-transport.md section 1.6, radio health). Both roles.
void add_ctl_health(bench::LineBuilder& line) {
    const ctl_transport::TransportCounters& ctl = g_ctl.counters();
    const bench::CtlDriverCounters& driver = g_driver.counters();
    const radio_runner::RunnerCounters& runner = g_runner.counters();
    const link_espnow::Stats radio = g_radio.stats();
    const link::LaneQueueStats lanes = g_radio.lane_stats();
    const link::LaneStats& rt = lanes.lanes[radio_session::LANE_RT];
    const link::LaneStats& ctl_lane = lanes.lanes[radio_session::LANE_CTL];
    const link::LaneStats& beacons = lanes.lanes[radio_session::LANE_BEACON];
    line.add_unsigned("ctl_sent", ctl.frames_sent)
        .add_unsigned("ctl_send_fail", ctl.send_failures)
        .add_unsigned("ctl_budget_wait", ctl.budget_waits)
        .add_unsigned("ctl_rtx", ctl.retransmissions)
        .add_unsigned("ctl_rx", ctl.frames_received)
        .add_unsigned("ctl_malformed", ctl.frames_malformed)
        .add_unsigned("ctl_opened", driver.opened)
        .add_unsigned("ctl_ended", driver.ended)
        .add_unsigned("ctl_abandoned", driver.runs_abandoned)
        .add_unsigned("ctl_lost", g_lossy.dropped())
        .add_unsigned("ctl_drop", g_lossy.drop_ppm())
        .add_text("keys", bench::keys_label_name(g_peer.label()))
        .add_unsigned("peer", g_peer.installed() ? 1 : 0)
        .add_unsigned("tx_ok", radio.tx_done_ok)
        .add_unsigned("tx_fail", radio.tx_done_fail)
        .add_unsigned("tx_refused", radio.tx_refused)
        .add_unsigned("tx_nomem", radio.tx_no_mem)
        .add_unsigned("rx_unclassified", radio.rx_unclassified)
        .add_unsigned("q_rt_drop", rt.dropped_oldest)
        .add_unsigned("q_rt_refuse", rt.refused)
        .add_unsigned("q_ctl_drop", ctl_lane.dropped_oldest)
        .add_unsigned("q_ctl_refuse", ctl_lane.refused)
        .add_unsigned("q_bcn_drop", beacons.dropped_oldest)
        .add_unsigned("q_bcn_refuse", beacons.refused)
        .add_unsigned("run_cycles", runner.cycles)
        .add_unsigned("run_cut", runner.cycles_cut_short)
        .add_unsigned("notice_drop", g_notices.dropped());
}

void print_stat_a() {
    char line[1024];
    bench::LineBuilder builder(line, sizeof(line), "stat");
    const radio_session::Counters& counters = g_session.counters();
    const bench::FaultCounters& faults = g_faulty.counters();
    builder.add("t", esp_timer_get_time())
        .add_text("role", "A")
        .add_unsigned("epoch", g_sequencer.epoch())
        .add_unsigned("counter", g_sequencer.next_counter())
        .add_unsigned("sent_rt", counters.sent_rt)
        .add_unsigned("sent_bcn", counters.sent_beacons)
        .add_unsigned("sent_ctl", counters.sent_ctl)
        .add_unsigned("send_fail", counters.send_failures)
        .add_unsigned("f_drop", faults.dropped)
        .add_unsigned("f_corrupt", faults.corrupted)
        .add_unsigned("f_dup", faults.duplicated)
        .add_unsigned("f_replay", faults.replayed_recent)
        .add_unsigned("f_replay_old", faults.replayed_old)
        .add_unsigned("f_stale", faults.stale_sent)
        .add_unsigned("f_foreign", g_publisher.foreign_sent)
        .add_unsigned("ring_drop", g_records.dropped());
    add_ctl_health(builder);
    add_heap(builder);
    builder.add_unsigned("stack_run", stack_free(g_runner_task))
        .add_unsigned("stack_cmd", stack_free(g_command_task))
        .add_unsigned("stack_out", stack_free(g_output_task));
    print_builder(builder, line);
}

void print_stat_b() {
    xSemaphoreTake(g_validator_lock, portMAX_DELAY);
    const bench::ValidatorTotals totals = g_validator.totals();
    const bool streaming = g_validator.streaming();
    xSemaphoreGive(g_validator_lock);
    const radio_session::Counters& counters = g_session.counters();
    const link_espnow::Stats radio = g_radio.stats();

    char line[1536];
    bench::LineBuilder builder(line, sizeof(line), "stat");
    builder.add("t", esp_timer_get_time())
        .add_text("role", "B")
        .add_unsigned("link_rx", radio.rx_frames)
        .add_unsigned("link_drop", radio.rx_dropped_queue_full + radio.rx_dropped_oversized)
        .add_unsigned("acc_rt", counters.accepted_rt)
        .add_unsigned("acc_pb", counters.accepted_project_beacons)
        .add_unsigned("acc_sb", counters.accepted_status_beacons)
        .add_unsigned("acc_ctl", counters.accepted_ctl)
        .add_unsigned("ignored_kind", counters.ignored_beacon_kinds);
    bench::add_reject_counts(builder, counters);
    builder.add_unsigned("gaps", totals.sequence_gaps)
        .add_unsigned("missing", totals.missing_frames)
        .add_unsigned("maxgap", totals.largest_gap)
        .add_unsigned("reorder", totals.reordered)
        .add_unsigned("epochs", totals.epoch_changes)
        .add("maxia_us", totals.max_interarrival_us)
        .add_unsigned("ia100", totals.interarrival_over_100ms)
        .add_unsigned("ia500", totals.interarrival_over_500ms)
        .add_unsigned("val_err", totals.value_errors)
        .add_unsigned("age_err", totals.age_errors)
        .add_unsigned("bind_err", totals.binding_errors)
        .add_unsigned("struct_err", totals.structure_errors)
        .add_unsigned("pb", totals.project_beacons)
        .add_unsigned("pb_inexact", totals.project_not_exact)
        .add_unsigned("pb_nocand", totals.project_not_candidate)
        .add_unsigned("sb", totals.status_beacons)
        .add_unsigned("sb_imm", totals.status_immediate)
        .add_unsigned("sb_ratev", totals.status_rate_violations)
        .add("sb_maxint_us", totals.max_status_interval_us)
        .add_unsigned("sb_missed", totals.status_interval_over_1500ms)
        .add_unsigned("rt_stopped", totals.rt_while_stopped)
        .add_unsigned("stale", totals.stale_events)
        .add_unsigned("fresh", totals.fresh_events)
        .add_unsigned("streaming", streaming ? 1 : 0);
    if (radio.rssi_count > 0) {
        builder.add("rssi_min", radio.rssi_min)
            .add("rssi_max", radio.rssi_max)
            .add_fixed("rssi_avg", radio.rssi_sum, radio.rssi_count, 1);
    }
    builder.add("noise", radio.noise_floor_last).add_unsigned("ring_drop", g_records.dropped());
    add_ctl_health(builder);
    add_heap(builder);
    builder.add_unsigned("stack_run", stack_free(g_runner_task))
        .add_unsigned("stack_tick", stack_free(g_tick_task))
        .add_unsigned("stack_cmd", stack_free(g_command_task))
        .add_unsigned("stack_out", stack_free(g_output_task));
    print_builder(builder, line);
}

void print_corpus(const corpus::CorpusReport& report) {
    char line[bench::RECORD_LINE_BYTES];
    for (const corpus::ClassResult& result : report.classes) {
        bench::LineBuilder builder(line, sizeof(line), "vec");
        builder.add_unsigned("class", result.wire_class)
            .add_text("label", result.label)
            .add_unsigned("pass", result.passed)
            .add_unsigned("fail", result.failed)
            .add_text("first", result.first_failure == nullptr ? "-" : result.first_failure);
        print_builder(builder, line);
    }
    bench::LineBuilder total(line, sizeof(line), "vec");
    total.add_text("class", "all").add_unsigned("pass", report.total_passed()).add_unsigned("fail", report.total_failed());
    print_builder(total, line);
}

void add_summary(bench::LineBuilder& line, const char* prefix, const bench::Summary& summary) {
    char key[24];
    const char* suffixes[5] = {"_p50", "_p95", "_p99", "_max", "_min"};
    const uint32_t values[5] = {summary.p50, summary.p95, summary.p99, summary.maximum, summary.minimum};
    for (std::size_t index = 0; index < 5; index = index + 1) {
        std::snprintf(key, sizeof(key), "%s%s", prefix, suffixes[index]);
        line.add_unsigned(key, ns(values[index]));
    }
}

void run_microbenchmarks(uint32_t iterations) {
    char line[bench::RECORD_LINE_BYTES * 2];
    multi_heap_info_t before = {};
    heap_caps_get_info(&before, MALLOC_CAP_DEFAULT);
    for (uint8_t index = 0; index < bench::BENCH_CASE_COUNT; index = index + 1) {
        const bench::MicrobenchResult result =
            bench::run_microbench(static_cast<bench::BenchCase>(index), iterations, &cycle_clock);
        bench::LineBuilder builder(line, sizeof(line), "mb");
        builder.add_text("role", role_name())
            .add_text("case", bench::bench_case_name(result.bench_case))
            .add_unsigned("body", result.body_bytes)
            .add_unsigned("frame", result.frame_bytes)
            .add_unsigned("n", result.iterations)
            .add_unsigned("bad", result.mismatches);
        add_summary(builder, "enc", result.encode);
        add_summary(builder, "seal", result.seal);
        add_summary(builder, "open", result.open);
        add_summary(builder, "dec", result.decode);
        print_builder(builder, line);
        // Let the idle task run between cases; the watchdog watches it.
        vTaskDelay(1);
    }
    multi_heap_info_t after = {};
    heap_caps_get_info(&after, MALLOC_CAP_DEFAULT);
    bench::LineBuilder builder(line, sizeof(line), "mbheap");
    builder.add_text("role", role_name())
        .add_unsigned("blocks_before", before.allocated_blocks)
        .add_unsigned("blocks_after", after.allocated_blocks)
        .add_unsigned("stack_cmd", stack_free(g_command_task))
        .add_unsigned("cpu_mhz", CPU_MHZ);
    print_builder(builder, line);
}

heap_trace_record_t g_heap_records[64];

void run_heap_probe(uint32_t seconds) {
    char line[bench::RECORD_LINE_BYTES * 2];
    if (heap_trace_init_standalone(g_heap_records, sizeof(g_heap_records) / sizeof(g_heap_records[0])) != ESP_OK ||
        heap_trace_start(HEAP_TRACE_ALL) != ESP_OK) {
        bench::LineBuilder builder(line, sizeof(line), "heap");
        builder.add_text("error", "trace_unavailable");
        print_builder(builder, line);
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(seconds * 1000));
    heap_trace_stop();
    const std::size_t count = heap_trace_get_count();

    bench::LineBuilder builder(line, sizeof(line), "heap");
    builder.add("t", esp_timer_get_time())
        .add_text("role", role_name())
        .add_unsigned("window_s", seconds)
        .add_unsigned("allocs", count)
        .add_unsigned("capacity", sizeof(g_heap_records) / sizeof(g_heap_records[0]));
    print_builder(builder, line);

    // Callers, for addr2line against the build's ELF. The bench's own code should not
    // appear; whatever does is the evidence either way.
    for (std::size_t index = 0; index < count && index < 16; index = index + 1) {
        heap_trace_record_t record = {};
        if (heap_trace_get(index, &record) != ESP_OK) {
            break;
        }
        bench::LineBuilder caller(line, sizeof(line), "alloc");
        caller.add_unsigned("i", index).add_unsigned("size", record.size);
        for (std::size_t depth = 0; depth < CONFIG_HEAP_TRACING_STACK_DEPTH; depth = depth + 1) {
            char key[8];
            std::snprintf(key, sizeof(key), "pc%u", static_cast<unsigned>(depth));
            const uint32_t pc = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(record.alloced_by[depth]));
            const uint8_t bytes[4] = {static_cast<uint8_t>(pc >> 24), static_cast<uint8_t>(pc >> 16),
                                      static_cast<uint8_t>(pc >> 8), static_cast<uint8_t>(pc)};
            caller.add_hex(key, bytes, sizeof(bytes));
        }
        print_builder(caller, line);
    }
}

wifi_ap_record_t g_scan_records[32];

void run_scan() {
    wifi_scan_config_t config = {};
    config.show_hidden = true;
    config.scan_type = WIFI_SCAN_TYPE_PASSIVE;
    config.scan_time.passive = 120;
    char line[bench::RECORD_LINE_BYTES];
    if (esp_wifi_scan_start(&config, true) != ESP_OK) {
        bench::LineBuilder builder(line, sizeof(line), "scan");
        builder.add_text("error", "scan_failed");
        print_builder(builder, line);
        return;
    }
    uint16_t count = sizeof(g_scan_records) / sizeof(g_scan_records[0]);
    esp_wifi_scan_get_ap_records(&count, g_scan_records);
    // Scanning leaves the home channel; go back to it.
    g_radio.set_channel(corpus::IDENTITY_CHANNEL);

    for (uint8_t channel = 1; channel <= 13; channel = channel + 1) {
        uint32_t aps = 0;
        int32_t strongest = -128;
        for (uint16_t index = 0; index < count; index = index + 1) {
            if (g_scan_records[index].primary == channel) {
                aps = aps + 1;
                if (g_scan_records[index].rssi > strongest) {
                    strongest = g_scan_records[index].rssi;
                }
            }
        }
        bench::LineBuilder builder(line, sizeof(line), "scan");
        builder.add_text("role", role_name()).add_unsigned("ch", channel).add_unsigned("aps", aps);
        if (aps > 0) {
            builder.add("rssi_max", strongest);
        }
        print_builder(builder, line);
    }
}

void set_reset_after_persist() {
    nvs_handle_t handle = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u8(handle, NVS_RESET_KEY, 1);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

// True once, on the boot after `reset-after-persist`: that boot persists its epoch and then
// restarts without sending, which is the reset-between-persistence-and-send boundary.
bool take_reset_after_persist() {
    nvs_handle_t handle = 0;
    uint8_t flag = 0;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    const bool set = nvs_get_u8(handle, NVS_RESET_KEY, &flag) == ESP_OK && flag != 0;
    if (set) {
        nvs_erase_key(handle, NVS_RESET_KEY);
        nvs_commit(handle);
    }
    nvs_close(handle);
    return set;
}

void print_help() {
    static const char* const LINES[] = {
        "OBB1 help rate <hz> | shape telemetry|zero|one|eight|sixteen|sixteen3|worst|max | stream on|off\n",
        "OBB1 help fault none|drop|corrupt|duplicate|replay|stale|foreign [every]\n",
        "OBB1 help bench [n] | heap [s] | vectors | scan | sweep | reset-after-persist | reboot | status\n",
        "OBB1 help mark <token>: echo it in a mark record; bench.py's capture keeps nothing before it\n",
        "OBB1 help ctl status <count> <hz> | ctl echo <bytes> <count> | ctl mutate\n",
        "OBB1 help ctl lmk good|bad | ctl pmk good|bad | ctl unpeer | ctl drop <ppm>\n",
    };
    for (const char* text : LINES) {
        print_line(text, std::strlen(text));
    }
}

void command_task(void*) {
    char buffer[96];
    std::size_t length = 0;
    while (true) {
        uint8_t byte = 0;
        if (usb_serial_jtag_read_bytes(&byte, 1, pdMS_TO_TICKS(100)) <= 0) {
            continue;
        }
        if (byte != '\n' && byte != '\r') {
            if (length + 1 < sizeof(buffer)) {
                buffer[length] = static_cast<char>(byte);
                length = length + 1;
            }
            continue;
        }
        buffer[length] = '\0';
        if (length == 0) {
            continue;
        }
        length = 0;

        bench::Command command;
        const bench::ParseResult parsed = bench::parse_command(buffer, command);
        char line[bench::RECORD_LINE_BYTES];
        bench::LineBuilder ack(line, sizeof(line), "cmd");
        ack.add("t", esp_timer_get_time()).add_text("result", bench::parse_result_name(parsed));
        print_builder(ack, line);
        if (parsed != bench::ParseResult::OK) {
            continue;
        }

        switch (command.kind) {
            case bench::CommandKind::BENCH:
                run_microbenchmarks(command.number);
                break;
            case bench::CommandKind::HEAP:
                run_heap_probe(command.number);
                break;
            case bench::CommandKind::VECTORS:
                print_corpus(corpus::run_corpus());
                break;
            case bench::CommandKind::SCAN:
                run_scan();
                break;
            case bench::CommandKind::RESET_AFTER_PERSIST:
                set_reset_after_persist();
                esp_restart();
                break;
            case bench::CommandKind::REBOOT:
                esp_restart();
                break;
            case bench::CommandKind::STATUS:
                if (ROLE_A) {
                    print_stat_a();
                } else {
                    print_stat_b();
                }
                break;
            case bench::CommandKind::HELP:
                print_help();
                break;
            case bench::CommandKind::MARK: {
                // The capture's marker: bench.py keeps nothing it read before this record, so
                // nothing the port held from before the capture opened is counted.
                bench::LineBuilder mark(line, sizeof(line), "mark");
                mark.add("t", esp_timer_get_time()).add_text("role", role_name()).add_text("token", command.token);
                print_builder(mark, line);
                break;
            }
            case bench::CommandKind::SWEEP:
                if (ROLE_A) {
                    xQueueSend(g_commands, &command, 0);
                } else {
                    run_sweep_b();
                }
                break;
            default:
                // Publisher state, the session, the transport and the peer belong to the runner.
                if ((ROLE_A || is_ctl_command(command.kind)) && xQueueSend(g_commands, &command, 0) != pdTRUE) {
                    bench::LineBuilder full(line, sizeof(line), "cmd");
                    full.add("t", esp_timer_get_time()).add_text("result", "QUEUE_FULL");
                    print_builder(full, line);
                }
                break;
        }
    }
}

void output_task(void*) {
    char line[bench::RECORD_LINE_BYTES];
    int64_t next_stat = esp_timer_get_time() + STAT_PERIOD_US;
    while (true) {
        bench::Record record;
        bool wrote = false;
        while (g_records.pop(record)) {
            const std::size_t length = bench::format_record(record, line, sizeof(line));
            if (length > 0) {
                print_line(line, length);
            }
            wrote = true;
        }
        Notice notice;
        while (g_notices.pop(notice)) {
            if (notice.length > 0) {
                print_line(notice.text, notice.length);
            }
            wrote = true;
        }
        if (esp_timer_get_time() >= next_stat) {
            next_stat = next_stat + STAT_PERIOD_US;
            if (ROLE_A) {
                print_stat_a();
            } else {
                print_stat_b();
            }
        }
        if (!wrote) {
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
}

uint32_t image_bytes() {
    const esp_partition_t* running = esp_ota_get_running_partition();
    if (running == nullptr) {
        return 0;
    }
    esp_partition_pos_t position = {running->address, running->size};
    esp_image_metadata_t metadata = {};
    if (esp_image_get_metadata(&position, &metadata) != ESP_OK) {
        return 0;
    }
    return metadata.image_len;
}

const char* optimisation() {
#if CONFIG_COMPILER_OPTIMIZATION_DEBUG
    return "debug";
#elif CONFIG_COMPILER_OPTIMIZATION_SIZE
    return "size";
#elif CONFIG_COMPILER_OPTIMIZATION_PERF
    return "perf";
#else
    return "none";
#endif
}

void print_boot(const char* epoch_state, esp_err_t radio_status) {
    char line[512];
    bench::LineBuilder builder(line, sizeof(line), "boot");
    const esp_app_desc_t* app = esp_app_get_description();
    builder.add("t", esp_timer_get_time())
        .add_text("role", role_name())
        .add_hex("mac", g_radio.local_address().data(), 6)
        .add_text("idf", app->idf_ver)
        .add_text("app", app->version)
        .add_unsigned("cpu_mhz", CPU_MHZ)
        .add_text("opt", optimisation())
        .add_unsigned("reset", static_cast<uint32_t>(esp_reset_reason()))
        .add_unsigned("image", image_bytes())
        .add_unsigned("channel", g_radio.channel())
        .add_text("epoch_state", epoch_state)
        .add_unsigned("epoch", g_sequencer.epoch())
        .add_text("radio", esp_err_to_name(radio_status))
        .add_text("crypto", crypto::backend_name());
    add_heap(builder);
    print_builder(builder, line);
}

StaticTask_t g_runner_tcb;
StackType_t g_runner_stack[8192 / sizeof(StackType_t)];
StaticTask_t g_tick_tcb;
StackType_t g_tick_stack[4096 / sizeof(StackType_t)];
StaticTask_t g_command_tcb;
StackType_t g_command_stack[8192 / sizeof(StackType_t)];
StaticTask_t g_output_tcb;
StackType_t g_output_stack[6144 / sizeof(StackType_t)];

}  // namespace

extern "C" void app_main(void) {
    g_print_lock = xSemaphoreCreateMutexStatic(&g_print_lock_storage);
    g_validator_lock = xSemaphoreCreateMutexStatic(&g_validator_lock_storage);
    g_commands = xQueueCreateStatic(8, sizeof(bench::Command), g_commands_buffer, &g_commands_storage);

    // The console port gets its driver, so output never blocks for long and the command task
    // can read whole lines from it.
    usb_serial_jtag_driver_config_t usb_config = {};
    usb_config.tx_buffer_size = 4096;
    usb_config.rx_buffer_size = 512;
    usb_serial_jtag_driver_install(&usb_config);
    usb_serial_jtag_vfs_use_driver();

    // NVS: the bench's epoch, and Wi-Fi's calibration data. A partition no version of the
    // products wrote can still hold an older layout; erasing it costs the bench its epoch
    // history and is reported, because a lost epoch can repeat a nonce under the test key.
    const char* epoch_state = "loaded";
    esp_err_t nvs = nvs_flash_init();
    if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "nvs: %s, erasing the nvs partition (prov_* untouched)", esp_err_to_name(nvs));
        nvs_flash_erase();
        nvs = nvs_flash_init();
        epoch_state = "nvs_erased";
    }

    // The epoch is persisted and incremented before anything is sent (D-045).
    if (nvs != ESP_OK || g_cell.open(NVS_NAMESPACE, NVS_EPOCH_KEY) != ESP_OK) {
        epoch_state = "nvs_unavailable";
    }
    const wire::SequencerStatus sequencer_status = g_sequencer.begin_boot(g_store);
    if (sequencer_status != wire::SequencerStatus::OK) {
        epoch_state = wire::sequencer_status_name(sequencer_status);
    }

    // The reset-between-persistence-and-send boundary: this boot has persisted its epoch and
    // restarts now, before its first protected frame.
    if (sequencer_status == wire::SequencerStatus::OK && take_reset_after_persist()) {
        char line[bench::RECORD_LINE_BYTES];
        bench::LineBuilder builder(line, sizeof(line), "persist_reset");
        builder.add_text("role", role_name()).add_unsigned("epoch_persisted", g_sequencer.epoch());
        print_builder(builder, line);
        vTaskDelay(pdMS_TO_TICKS(50));
        esp_restart();
    }

    // The vector corpus before anything else runs: key derivation allocates in mbedTLS,
    // and this is not steady state.
    const corpus::CorpusReport corpus_report = corpus::run_corpus();

    link_espnow::Config radio_config;
    radio_config.channel = corpus::IDENTITY_CHANNEL;
    // D-080: received frames queue by plane, RT and beacons latest wins, ctl first in first out,
    // and the runner task takes them: the link starts no delivery task of its own.
    radio_config.lanes = radio_session::RECEIVE_LANES;
    radio_config.lane_count = radio_session::RECEIVE_LANE_COUNT;
    radio_config.classifier = &radio_session::lane_for;
    radio_config.own_delivery_task = false;
    const esp_err_t radio_status = g_radio.start(radio_config);

    g_session.set_cycle_clock(&cycle_clock);
    g_session.configure(session_config());
    g_ctl.set_random(&transport_random, nullptr);
    g_peer.set_transport(&g_ctl);
    g_driver.configure(driver_config());
    if (ROLE_A) {
        g_foreign_sequencer.begin_boot(g_foreign_store);
        radio_session::SessionConfig foreign = session_config();
        foreign.broadcast_key = to_array(corpus::IDENTITY_FOREIGN_KEY);
        foreign.project_id[0] = static_cast<uint8_t>(foreign.project_id[0] ^ 0xff);
        g_foreign.configure(foreign);

        g_target.begin_boot(to_array(corpus::IDENTITY_STATUS_BOOT_NONCE));
        update_status_provider();
        g_ctl.set_responder(&g_dispatch);
        g_runner.set_transport(&g_ctl);
        g_runner.set_publisher(&g_publisher_a);
        g_runner.set_receiver(&g_receiver_a);
    } else {
        g_validator.set_project_reference(corpus::BEACON_CASES[0].body.data, corpus::BEACON_CASES[0].body.length);
        g_validator.set_status_reference(reference_status_beacon());
        g_validator.set_cycles_per_us(CPU_MHZ);
        g_validator.set_cycle_clock(&cycle_clock);
        // Test equipment only: tells another project's frames apart from noise.
        g_session.set_diagnostic_foreign_key(to_array(corpus::IDENTITY_FOREIGN_KEY));
        g_ctl.set_responder(&g_dispatch);
        // No transport on the runner: BenchReceiver hands ctl frames on, so the validator sees
        // role A's counters, and the runner task polls the transport after each cycle.
        g_runner.set_publisher(&g_hello);
        g_runner.set_receiver(&g_receiver);
    }

    print_boot(epoch_state, radio_status);
    print_corpus(corpus_report);
    if (radio_status != ESP_OK || sequencer_status != wire::SequencerStatus::OK) {
        ESP_LOGE(TAG, "radio %s, sequencer %s: nothing will be sent", esp_err_to_name(radio_status),
                 wire::sequencer_status_name(sequencer_status));
    }

    g_output_task = xTaskCreateStaticPinnedToCore(&output_task, "bench_out", sizeof(g_output_stack) / sizeof(StackType_t),
                                                  nullptr, OUTPUT_PRIORITY, g_output_stack, &g_output_tcb, BENCH_CORE);
    g_command_task = xTaskCreateStaticPinnedToCore(&command_task, "bench_cmd", sizeof(g_command_stack) / sizeof(StackType_t),
                                                   nullptr, COMMAND_PRIORITY, g_command_stack, &g_command_tcb, BENCH_CORE);
    // Role A publishes only with a persisted epoch. Role B receives and validates whatever
    // happened to its own epoch; without one, its hello and ctl sends are refused by the
    // session, which counts them.
    const bool can_run = radio_status == ESP_OK && (!ROLE_A || sequencer_status == wire::SequencerStatus::OK);
    if (can_run) {
        if (ROLE_A) {
            esp_timer_create_args_t timer = {};
            timer.callback = &rt_timer_fired;
            timer.name = "bench_rt";
            esp_timer_create(&timer, &g_rt_timer);
        }
        g_runner_task = xTaskCreateStaticPinnedToCore(&runner_task, "bench_run", sizeof(g_runner_stack) / sizeof(StackType_t),
                                                      nullptr, RUNNER_PRIORITY, g_runner_stack, &g_runner_tcb, BENCH_CORE);
    }
    if (!ROLE_A) {
        g_tick_task = xTaskCreateStaticPinnedToCore(&tick_task, "bench_tick", sizeof(g_tick_stack) / sizeof(StackType_t),
                                                    nullptr, TICK_PRIORITY, g_tick_stack, &g_tick_tcb, BENCH_CORE);
    }
}
