#pragma once

// Step 5's radio on the host: a Hub and Gauges on link_loopback, each on its own radio runner,
// each configured from a provisioning bundle that validate_bundle() accepted.
//
// The Hub is the product's parts: rt_publisher from the committed dictionary, hub_runtime's
// Roster and RadioStatus, ctl_dispatch answering GetStatus through a CommandTarget. A Gauge is
// gauge_link's configuration and join, rt_receiver, and gauge_ui's interpreter. Only ESP-NOW is
// missing: a FakeNative table stands for its peer table, so a test can see the LMK each side
// installed.
//
// The keys are arbitrary test bytes made here. A device uses only the keys in its bundle
// (D-060).

#include "obduck/beacon/beacon.hpp"
#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/crypto/crypto.hpp"
#include "obduck/ctl_dispatch/client.hpp"
#include "obduck/ctl_dispatch/dispatcher.hpp"
#include "obduck/ctl_transport/ctl_transport.hpp"
#include "obduck/gauge_link/gauge_link.hpp"
#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/hub_runtime/radio_peers.hpp"
#include "obduck/link_loopback/link_loopback.hpp"
#include "obduck/product_stack/topic_plan.hpp"
#include "obduck/provisioning/bundle.hpp"
#include "obduck/radio_runner/radio_runner.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"
#include "obduck/rt_receiver/rt_receiver.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "pb_encode.h"

#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace obduck {
namespace radio_rig {

const link::Address HUB_MAC = {{0x02, 0xaa, 0x00, 0x00, 0x00, 0x01}};
const link::Address GAUGE_A_MAC = {{0x02, 0xcc, 0x00, 0x00, 0x00, 0x20}};
const link::Address GAUGE_B_MAC = {{0x02, 0xcc, 0x00, 0x00, 0x00, 0x21}};
// Nobody's: a beacon source no Hub of the project sits at.
const link::Address OTHER_MAC = {{0x02, 0xdd, 0x00, 0x00, 0x00, 0x01}};

constexpr uint8_t GAUGE_A_ADDRESS = 0x20;
// Not the next after A: an address is what the bundle says, never a roster position.
constexpr uint8_t GAUGE_B_ADDRESS = 0x2A;
constexpr uint32_t REVISION = 3;
constexpr uint32_t CHANNEL = 6;
const char* const HUB_HARDWARE = "esp32s3-hub";
const char* const GAUGE_HARDWARE = "waveshare-amoled-143";

// The world's clock, in milliseconds. The Hub's and the Gauges' monotonic clocks are the same
// here; bridge_rx_test is where they differ.
inline uint32_t& now_ms_ref() {
    static uint32_t now = 0;
    return now;
}

inline uint32_t clock_ms() {
    return now_ms_ref();
}

inline std::string committed_dictionary() {
    const std::string path =
        std::string(vectors::testvectors_directory()) + "/../generated/sigdict_canonical_v1.txt";
    std::ifstream file(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
}

// ESP-NOW's limit on encrypted peers, as fw_hub's sdkconfig.defaults sets it. Read from the file
// the Hub's build reads, so a test here sees the limit the Hub's image is built with.
inline std::size_t hub_encrypted_peer_limit() {
    const std::string path =
        std::string(vectors::testvectors_directory()) + "/../../fw_hub/sdkconfig.defaults";
    std::ifstream file(path);
    const std::string key = "CONFIG_ESP_WIFI_ESPNOW_MAX_ENCRYPT_NUM=";
    std::string line;
    while (std::getline(file, line)) {
        if (line.compare(0, key.size(), key) == 0) {
            return static_cast<std::size_t>(std::strtoul(line.c_str() + key.size(), nullptr, 10));
        }
    }
    std::abort();
}

// ESP-IDF's own default for that limit: what a stale sdkconfig gave the Hub.
constexpr std::size_t IDF_DEFAULT_ENCRYPTED_PEERS = 7;

inline std::string replaced(std::string text, const std::string& from, const std::string& to) {
    const std::size_t at = text.find(from);
    if (at == std::string::npos) {
        std::abort();
    }
    text.replace(at, from.size(), to);
    return text;
}

template <typename BytesField>
void fill_field(BytesField& field, std::size_t length, uint8_t seed) {
    field.size = static_cast<pb_size_t>(length);
    for (std::size_t index = 0; index < length; index = index + 1) {
        field.bytes[index] = static_cast<uint8_t>(seed + 7 * index);
    }
}

template <typename BytesField>
void copy_mac(BytesField& field, const link::Address& mac) {
    field.size = 6;
    std::memcpy(field.bytes, mac.data(), 6);
}

// What every device in the project shares, and what each edge shares.
struct Project {
    uint8_t project_seed = 0x10;
    uint8_t broadcast_seed = 0x31;
    uint8_t hub_id_seed = 0x40;
    uint8_t gauge_a_id_seed = 0x70;
    uint8_t gauge_b_id_seed = 0xa0;
    uint8_t root_a_seed = 0x21;
    uint8_t root_b_seed = 0x51;
    uint32_t hub_revision = REVISION;
    std::string hub_dictionary = committed_dictionary();
    // The Hub's roster lists Gauge B before Gauge A, so neither address is its position.
    bool roster_reversed = false;
    // Gauges past A and B, to fill the roster: at 0x30 upward, MACs 02:cc:00:00:01:nn.
    std::size_t more_gauges = 0;
};

inline link::Address extra_gauge_mac(std::size_t index) {
    return {{0x02, 0xcc, 0x00, 0x00, 0x01, static_cast<uint8_t>(index)}};
}

inline void set_common(provisioning::Bundle& bundle, const Project& project, uint8_t own_seed,
                       uint32_t role, const char* hardware, uint32_t revision,
                       const std::string& dictionary) {
    bundle.format_version = 1;
    fill_field(bundle.project_id, 16, project.project_seed);
    bundle.project_revision = revision;
    fill_field(bundle.device_id, 16, own_seed);
    bundle.role = static_cast<obduck_ctl_DeviceRole>(role);
    std::strcpy(bundle.hardware, hardware);
    bundle.espnow_channel = CHANNEL;
    fill_field(bundle.broadcast_key, 32, project.broadcast_seed);
    std::memcpy(bundle.signal_dictionary.bytes, dictionary.data(), dictionary.size());
    bundle.signal_dictionary.size = static_cast<pb_size_t>(dictionary.size());
}

inline std::unique_ptr<provisioning::Bundle> hub_bundle(const Project& project) {
    std::unique_ptr<provisioning::Bundle> bundle(new provisioning::Bundle);
    *bundle = obduck_provisioning_ProvisioningBundle_init_zero;
    set_common(*bundle, project, project.hub_id_seed, obduck_ctl_DeviceRole_DEVICE_ROLE_HUB,
               HUB_HARDWARE, project.hub_revision, project.hub_dictionary);
    bundle->roster_count = static_cast<pb_size_t>(2 + project.more_gauges);
    obduck_provisioning_RosterEntry& a = bundle->roster[project.roster_reversed ? 1 : 0];
    fill_field(a.device_id, 16, project.gauge_a_id_seed);
    copy_mac(a.factory_mac, GAUGE_A_MAC);
    a.role = obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE;
    fill_field(a.pair_root, 32, project.root_a_seed);
    a.logical_address = GAUGE_A_ADDRESS;
    obduck_provisioning_RosterEntry& b = bundle->roster[project.roster_reversed ? 0 : 1];
    fill_field(b.device_id, 16, project.gauge_b_id_seed);
    copy_mac(b.factory_mac, GAUGE_B_MAC);
    b.role = obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE;
    fill_field(b.pair_root, 32, project.root_b_seed);
    b.logical_address = GAUGE_B_ADDRESS;
    for (std::size_t index = 0; index < project.more_gauges; index = index + 1) {
        obduck_provisioning_RosterEntry& more = bundle->roster[2 + index];
        fill_field(more.device_id, 16, static_cast<uint8_t>(0xc0 + 2 * index));
        copy_mac(more.factory_mac, extra_gauge_mac(index));
        more.role = obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE;
        fill_field(more.pair_root, 32, static_cast<uint8_t>(0x60 + 3 * index));
        more.logical_address = static_cast<uint32_t>(0x30 + index);
    }
    return bundle;
}

struct GaugeOptions {
    bool second = false;
    uint32_t revision = REVISION;
    std::string dictionary = committed_dictionary();
    // The Gauge's copy of its pair root differs from the Hub's: it can never prove the Hub.
    bool wrong_pair_root = false;
};

inline std::unique_ptr<provisioning::Bundle> gauge_bundle(const Project& project,
                                                          const GaugeOptions& options) {
    std::unique_ptr<provisioning::Bundle> bundle(new provisioning::Bundle);
    *bundle = obduck_provisioning_ProvisioningBundle_init_zero;
    set_common(*bundle, project, options.second ? project.gauge_b_id_seed : project.gauge_a_id_seed,
               obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE, GAUGE_HARDWARE, options.revision,
               options.dictionary);
    fill_field(bundle->hub_device_id, 16, project.hub_id_seed);
    const uint8_t root_seed = options.second ? project.root_b_seed : project.root_a_seed;
    fill_field(bundle->hub_pair_root, 32,
               static_cast<uint8_t>(options.wrong_pair_root ? root_seed ^ 0x80 : root_seed));
    bundle->logical_address = options.second ? GAUGE_B_ADDRESS : GAUGE_A_ADDRESS;
    return bundle;
}

class CanonicalCheck : public provisioning::DictionaryCheck {
public:
    bool is_canonical(const uint8_t* text, std::size_t length) const override {
        gauge_ui::SignalDictionary dictionary;
        return dictionary.parse(text, length) == gauge_ui::ParseStatus::OK;
    }
};

// Encodes the bundle and puts it through validate_bundle() as CommitProvision would, so no
// device here runs on a bundle a real one would refuse. Returns the decoded copy.
inline std::unique_ptr<provisioning::Bundle> validated(const provisioning::Bundle& bundle,
                                                       provisioning::BundleError* error_out = nullptr) {
    std::vector<uint8_t> bytes(obduck_provisioning_ProvisioningBundle_size + 16, 0);
    pb_ostream_t stream = pb_ostream_from_buffer(bytes.data(), bytes.size());
    if (!pb_encode(&stream, obduck_provisioning_ProvisioningBundle_fields, &bundle)) {
        std::abort();
    }
    provisioning::BundleExpectation expected;
    expected.device_id = bundle.device_id.bytes;
    expected.role = static_cast<uint32_t>(bundle.role);
    expected.hardware = bundle.hardware;
    expected.project_id = bundle.project_id.bytes;
    expected.project_revision = bundle.project_revision;
    std::unique_ptr<provisioning::Bundle> decoded(new provisioning::Bundle);
    const CanonicalCheck check;
    const provisioning::BundleValidation result =
        provisioning::validate_bundle(bytes.data(), stream.bytes_written, expected, check, *decoded);
    if (error_out != nullptr) {
        *error_out = result.error;
    }
    if (!result.ok()) {
        return nullptr;
    }
    return decoded;
}

class MemoryEpochStore : public wire::EpochStore {
public:
    wire::EpochLoad load_epoch(uint16_t& epoch_out) override {
        epoch_out = epoch;
        return wire::EpochLoad::FOUND;
    }
    bool store_epoch(uint16_t value) override {
        epoch = value;
        return true;
    }
    uint16_t epoch = 5;
};

// The link's frames, filed for the runner to take, as EspNowLink files them without a delivery
// task of its own.
class QueueSource final : public radio_runner::FrameSource {
public:
    static void on_frame(void* context, const link::Frame& frame) {
        link::Received item;
        item.frame = frame;
        item.arrival_us = static_cast<int64_t>(now_ms_ref()) * 1000;
        static_cast<QueueSource*>(context)->frames.push_back(item);
    }

    bool take(link::Received& out) override {
        if (frames.empty()) {
            return false;
        }
        out = frames.front();
        frames.pop_front();
        return true;
    }

    std::deque<link::Received> frames;
};

// ESP-NOW's native peer table: MAC to LMK. Every peer here has an LMK, so every one counts
// against ESP-NOW's encrypted-peer limit, and an add past it is refused as esp_now_add_peer()
// refuses it.
class FakeNative final : public radio_runner::NativePeers {
public:
    bool add_native_peer(const link::Address& mac, const uint8_t* lmk) override {
        adds = adds + 1;
        if (refuse || (refuse_one && mac == refused_mac)) {
            return false;
        }
        if (table.count(mac) == 0 && table.size() >= encrypted_limit) {
            limit_refusals = limit_refusals + 1;
            return false;
        }
        std::array<uint8_t, 16> copy = {};
        std::memcpy(copy.data(), lmk, copy.size());
        table[mac] = copy;
        return true;
    }

    void remove_native_peer(const link::Address& mac) override {
        removes = removes + 1;
        table.erase(mac);
    }

    std::map<link::Address, std::array<uint8_t, 16>> table;
    bool refuse = false;
    bool refuse_one = false;
    link::Address refused_mac = {};
    std::size_t encrypted_limit = IDF_DEFAULT_ENCRYPTED_PEERS;
    int adds = 0;
    int removes = 0;
    int limit_refusals = 0;
};

inline uint32_t next_random(void* context) {
    uint32_t* state = static_cast<uint32_t*>(context);
    *state = *state * 1664525u + 1013904223u;
    return *state;
}

class PublisherLive final : public usb_protocol::StatusSource {
public:
    explicit PublisherLive(const rt_publisher::HubPublisher& publisher) : publisher_(publisher) {
    }
    usb_protocol::LiveStatus live_status() const override {
        usb_protocol::LiveStatus live;
        live.streaming = publisher_.streaming();
        live.uptime_us = static_cast<uint64_t>(now_ms_ref()) * 1000u;
        return live;
    }

private:
    const rt_publisher::HubPublisher& publisher_;
};

const boot_identity::BootNonce HUB_BOOT_NONCE = {
    {0x3c, 0x91, 0x02, 0x7e, 0x44, 0x05, 0xb6, 0x07, 0x18, 0x09, 0xfa, 0x0b, 0x2c, 0x0d, 0x6e, 0x0f}};

struct HubDevice {
    explicit HubDevice(link_loopback::LoopbackNetwork& network) : link(network, HUB_MAC) {
        native.encrypted_limit = hub_encrypted_peer_limit();
    }

    link_loopback::LoopbackLink link;
    MemoryEpochStore epochs;
    wire::NonceSequencer sequencer;
    radio_session::RadioSession session{link, sequencer};
    QueueSource source;
    radio_runner::RadioRunner runner{session, source};
    ctl_transport::StreamSlot slots[4];
    ctl_transport::CtlTransport transport{session, slots, 4};
    uint32_t random_state = 99;
    rt_publisher::TopicPlan plan;
    rt_publisher::SimulatedTopic topic;
    rt_publisher::HubPublisher publisher{session, topic};
    hub_runtime::RtDuty duty{publisher};
    boot_identity::CommandTarget target;
    PublisherLive live{publisher};
    hub_runtime::RadioStatus status{&live, publisher};
    ctl_dispatch::CtlDispatcher dispatch{target, status};
    hub_runtime::Roster roster;
    hub_runtime::PeerResult results[hub_runtime::MAX_ROSTER];
    std::size_t installed = 0;
    FakeNative native;
    rt_publisher::HubIdentity identity;

    // Configures everything from the validated bundle, as fw_hub's hub_radio does.
    bool start(const provisioning::Bundle& bundle, bool status_names_another_hub = false) {
        radio_session::SessionConfig config;
        config.own_address = rt_publisher::HUB_ADDRESS;
        std::memcpy(config.project_id.data(), bundle.project_id.bytes, 16);
        std::memcpy(config.own_device_id.data(), bundle.device_id.bytes, 16);
        std::memcpy(config.broadcast_key.data(), bundle.broadcast_key.bytes, 32);
        if (!session.configure(config) || sequencer.begin_boot(epochs) != wire::SequencerStatus::OK) {
            return false;
        }
        link.set_receive_handler(&QueueSource::on_frame, &source);
        transport.set_random(&next_random, &random_state);
        transport.set_responder(&dispatch);
        runner.set_transport(&transport);
        runner.set_publisher(&duty);
        if (!target.begin_boot(HUB_BOOT_NONCE)) {
            return false;
        }

        roster.load(bundle);
        installed = roster.install(session, native, results);

        if (product_stack::topic_plan_from_dictionary(bundle.signal_dictionary.bytes,
                                                      bundle.signal_dictionary.size,
                                                      plan) != product_stack::PlanStatus::OK) {
            return false;
        }
        topic.attach(plan);
        crypto::Sha256Digest dictionary = {};
        crypto::sha256(bundle.signal_dictionary.bytes, bundle.signal_dictionary.size, dictionary);

        usb_protocol::DeviceState state;
        state.project_id.assign(bundle.project_id.bytes, 16);
        state.device_id.assign(bundle.device_id.bytes, 16);
        if (status_names_another_hub) {
            uint8_t other[16] = {};
            std::memset(other, 0x5a, sizeof(other));
            state.device_id.assign(other, sizeof(other));
        }
        state.project_revision = bundle.project_revision;
        state.dictionary_sha256.assign(dictionary.data(), dictionary.size());
        state.firmware_version.assign("host-test");
        status.set_identity(hub_runtime::hub_identity_from(state));

        identity = rt_publisher::HubIdentity();
        identity.project_id = config.project_id;
        identity.hub_device_id = config.own_device_id;
        identity.project_revision = bundle.project_revision;
        std::memcpy(identity.dictionary_sha256.data(), dictionary.data(), 32);
        identity.espnow_channel = static_cast<uint8_t>(bundle.espnow_channel);
        identity.boot_nonce = HUB_BOOT_NONCE;
        return publisher.start(identity, now_ms_ref());
    }

    // The Hub restarts: its next frames carry a new epoch. The publisher keeps its schedule, so
    // the new boot's RT reaches a Gauge before its next ProjectBeacon, as when the first beacon
    // of a boot is lost.
    bool restart() {
        return sequencer.begin_boot(epochs) == wire::SequencerStatus::OK;
    }

    // The Hub's ProjectBeacon names another dictionary from its next tick, in the same boot.
    bool announce_dictionary(const crypto::Sha256Digest& dictionary) {
        std::memcpy(identity.dictionary_sha256.data(), dictionary.data(), dictionary.size());
        return publisher.start(identity, now_ms_ref());
    }

    void cycle() {
        runner.run_once(static_cast<uint64_t>(now_ms_ref()) * 1000u);
    }
};

struct GaugeDevice {
    GaugeDevice(link_loopback::LoopbackNetwork& network, const link::Address& mac) : link(network, mac) {
        // A Gauge holds one encrypted peer, the Hub: replacing a candidate removes the old one
        // first, so this never refuses.
        native.encrypted_limit = 1;
    }

    link_loopback::LoopbackLink link;
    MemoryEpochStore epochs;
    wire::NonceSequencer sequencer;
    radio_session::RadioSession session{link, sequencer};
    QueueSource source;
    radio_runner::RadioRunner runner{session, source};
    ctl_transport::StreamSlot slots[2];
    ctl_transport::CtlTransport transport{session, slots, 2};
    uint32_t random_state = 7;
    // A Gauge answers Echo and closes commands UNSUPPORTED.
    ctl_dispatch::CtlDispatcher dispatch;
    ctl_dispatch::CtlClient client;
    FakeNative native;
    gauge_ui::SignalDictionary dictionary;
    gauge_link::RadioConfig config;
    gauge_link::ConfigStatus config_status = gauge_link::ConfigStatus::NOT_A_GAUGE;
    rt_receiver::HubReceiver receiver{dictionary, &clock_ms};
    std::unique_ptr<gauge_link::HubJoin> join;
    gauge_ui::LayoutInterpreter interpreter;
    uint32_t resolved_generation = 0;

    // As fw_gauge does: the configuration from the bundle, then the radio.
    bool start(const provisioning::Bundle& bundle) {
        config_status = gauge_link::radio_config_from_bundle(bundle, dictionary, config);
        if (config_status != gauge_link::ConfigStatus::OK) {
            return false;
        }
        if (!session.configure(config.session) ||
            sequencer.begin_boot(epochs) != wire::SequencerStatus::OK) {
            return false;
        }
        link.set_receive_handler(&QueueSource::on_frame, &source);
        transport.set_random(&next_random, &random_state);
        transport.set_responder(&dispatch);
        runner.set_transport(&transport);
        runner.set_receiver(&receiver);
        receiver.set_expectation(config.expectation);
        join.reset(new gauge_link::HubJoin(session, native, transport, client, config));
        interpreter.set_dictionary(&dictionary);
        return true;
    }

    void cycle() {
        const uint64_t now_us = static_cast<uint64_t>(now_ms_ref()) * 1000u;
        runner.run_once(now_us);
        link::Address candidate = {};
        while (receiver.take_candidate(candidate)) {
            join->on_candidate(candidate, now_us);
        }
        join->poll(now_us);
    }

    gauge_ui::RenderPlan render() {
        if (receiver.binding_generation() != resolved_generation) {
            // As fw_gauge does: names resolve only against a bound dictionary.
            resolved_generation = receiver.binding_generation();
            interpreter.set_dictionary(&dictionary);
        }
        gauge_ui::RenderPlan plan;
        interpreter.evaluate(receiver.snapshot(), now_ms_ref(), plan);
        return plan;
    }
};

}  // namespace radio_rig
}  // namespace obduck
