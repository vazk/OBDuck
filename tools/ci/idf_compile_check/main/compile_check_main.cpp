// Compile-and-link check for every shippable shared component.
//
// Each function below calls into one component and uses the result, so the component is not
// only compiled for esp32s3 but linked into an image: a symbol the linker discards proves
// less than one it has to resolve. The calls are the smallest meaningful round trips the
// component offers, not tests; the host suites are the tests.
//
// This runs on no board. If it ever did, it would print one line per component and stop.

#include "obduck/beacon/beacon.hpp"
#include "obduck/bootstrap/device.hpp"
#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/bridge_rx/bridge_rx.hpp"
#include "obduck/crypto/crypto.hpp"
#include "obduck/e2e_envelope/envelope.hpp"
#include "obduck/gauge_management/gauge_management.hpp"
#include "obduck/gauge_ui/burn_in.hpp"
#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/gauge_ui/interpreter.hpp"
#include "obduck/gauge_ui/layout.hpp"
#include "obduck/gauge_ui/snapshot.hpp"
#include "obduck/epoch_store/epoch_store.hpp"
#include "obduck/epoch_store_nvs/nvs_epoch_cell.hpp"
#include "obduck/hub_admin/hub_admin.hpp"
#include "obduck/join_proof/join_proof.hpp"
#include "obduck/link/link.hpp"
#include "obduck/link_espnow/espnow_receive_link.hpp"
#include "obduck/link_espnow/link_espnow.hpp"
#include "obduck/pair_keys/pair_keys.hpp"
#include "obduck/provisioning/bundle.hpp"
#include "obduck/provisioning/config_store.hpp"
#include "obduck/provisioning/staging_store.hpp"
#include "obduck/provisioning/usb_activator.hpp"
#include "obduck/provisioning_flash/partition_storage.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/product_stack/product_stack.hpp"
#include "obduck/product_stack/topic_plan.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"
#include "obduck/srp6a/srp_server.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_transport/product_pump.hpp"
#include "obduck/usb_transport/product_session.hpp"
#include "obduck/wire/frame.hpp"
#include "obduck/wire/net_header.hpp"
#include "obduck/wire/nonce.hpp"
#include "obduck/wire/replay.hpp"
#include "obduck/wire/rt.hpp"

#include "esp_srp.h"
#include "pb_encode.h"
#include "usb.pb.h"

#include "esp_log.h"
#include "esp_random.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace {

// Named so its member function can be referenced; product_pump.hpp's class is not a
// template and this is the shortest way to make the linker resolve it.
using ProductPumpHolder = obduck::usb_transport::ProductPump;

const char* TAG = "compile_check";

// Large objects live here rather than on app_main's stack.
uint8_t g_rt_body[obduck::wire::MAX_PLAINTEXT_BYTES] = {};
uint8_t g_frame[obduck::wire::MAX_FRAME_BYTES] = {};
uint8_t g_plaintext[obduck::wire::MAX_PLAINTEXT_BYTES] = {};
uint8_t g_usb_record[obduck::usb_protocol::MAX_WIRE_RECORD_SIZE] = {};
obduck::usb_protocol::RecordReceiver g_receiver;
obduck::usb_protocol::MemoryStagingStore<1024> g_staging;
// The decoded bundle carries an 8 KB dictionary: static, never a task's stack.
obduck::provisioning::Bundle g_bundle;

class MemoryEpochStore : public obduck::wire::EpochStore {
public:
    obduck::wire::EpochLoad load_epoch(uint16_t& epoch_out) override {
        epoch_out = stored_;
        return obduck::wire::EpochLoad::FOUND;
    }

    bool store_epoch(uint16_t epoch) override {
        stored_ = epoch;
        return true;
    }

private:
    uint16_t stored_ = 0;
};

// The dispatcher takes an injected digest; the compile check needs one that links, not one
// that is strong.
class CountingDigest : public obduck::usb_protocol::Digest {
public:
    void reset() override {
        total_ = 0;
    }

    void update(const uint8_t* data, std::size_t length) override {
        for (std::size_t index = 0; index < length; index = index + 1) {
            total_ = total_ + data[index];
        }
    }

    void finish(uint8_t* out_32) override {
        std::memset(out_32, 0, 32);
        out_32[0] = static_cast<uint8_t>(total_);
    }

private:
    uint32_t total_ = 0;
};

bool check_link() {
    const bool broadcast = obduck::link::is_broadcast(obduck::link::ADDRESS_BROADCAST);
    ESP_LOGI(TAG, "link: mtu %u, OK is %s", static_cast<unsigned>(obduck::link::LINK_MAX_PAYLOAD_BYTES),
             obduck::link::status_name(obduck::link::Status::OK));
    return broadcast;
}

bool check_crypto() {
    const uint8_t input[3] = {'a', 'b', 'c'};
    obduck::crypto::Sha256Digest digest = {};
    obduck::crypto::sha256(input, sizeof(input), digest);
    ESP_LOGI(TAG, "crypto: backend %s, sha256('abc') starts %02x%02x", obduck::crypto::backend_name(),
             digest[0], digest[1]);
    // FIPS 180-4 example: SHA-256("abc") = ba7816bf ...
    return digest[0] == 0xba && digest[1] == 0x78;
}

bool check_wire() {
    using namespace obduck::wire;

    MemoryEpochStore store;
    NonceSequencer sequencer;
    if (sequencer.begin_boot(store) != SequencerStatus::OK) {
        return false;
    }

    NetHeader header;
    header.src = 1;
    header.plane = static_cast<uint8_t>(Plane::RT);
    if (sequencer.next_into(header) != SequencerStatus::OK) {
        return false;
    }

    RtGroup group;
    group.age_ms = 0;
    group.present = 0x0003;
    group.values[0] = 1.0f;
    group.values[1] = 2.0f;

    RtBodyHeader body_header;
    body_header.dict_id = 1;
    body_header.topic_id = 1;
    body_header.t_us = 0;

    std::size_t body_length = 0;
    if (encode_rt_body(body_header, &group, 1, g_rt_body, sizeof(g_rt_body), body_length) !=
        RtEncodeStatus::OK) {
        return false;
    }

    const obduck::crypto::AeadKey key = {};
    std::size_t frame_length = 0;
    if (protect_frame(key, header, g_rt_body, body_length, g_frame, sizeof(g_frame), frame_length) !=
        ProtectStatus::OK) {
        return false;
    }

    NetHeader parsed;
    std::size_t plaintext_length = 0;
    if (open_frame(key, g_frame, frame_length, parsed, g_plaintext, sizeof(g_plaintext),
                   plaintext_length) != OpenStatus::OK) {
        return false;
    }

    RtReader reader;
    if (reader.parse(g_plaintext, plaintext_length) != RtDecodeStatus::OK) {
        return false;
    }

    ReplayTable replay;
    const ReplayVerdict verdict = replay.check_and_update(parsed.src, parsed.epoch, parsed.counter);

    ESP_LOGI(TAG, "wire: %u-byte frame, %u groups, replay %s", static_cast<unsigned>(frame_length),
             static_cast<unsigned>(reader.group_count()), replay_verdict_name(verdict));
    return verdict == ReplayVerdict::ACCEPT && reader.group_count() == 1;
}

bool check_pair_keys() {
    using namespace obduck::pair_keys;

    const ProjectId project = {};
    DeviceId first = {};
    DeviceId second = {};
    second[15] = 1;
    const PairRoot root = {};

    PairContext context;
    if (context.begin(project, first, second, root) != DeriveStatus::OK) {
        return false;
    }
    EspnowLmk lmk = {};
    const DeriveStatus status = derive_espnow_lmk(context, lmk);
    ESP_LOGI(TAG, "pair_keys: lmk derivation %s", derive_status_name(status));
    return status == DeriveStatus::OK;
}

// The vendored ESP-IDF SRP6a (D-096): a server public value B from a salt and verifier, the
// first half of what the class-12 bootstrap asks of it.
bool check_srp6a() {
    esp_srp_handle_t* handle = esp_srp_init(ESP_NG_3072);
    if (handle == nullptr) {
        return false;
    }
    const char salt[16] = {1};
    const char verifier[1] = {4};
    char* bytes_b = nullptr;
    int length_b = 0;
    const bool ok = esp_srp_set_salt_verifier(handle, salt, sizeof(salt), verifier, sizeof(verifier)) == ESP_OK &&
                    esp_srp_srv_pubkey_from_salt_verifier(handle, &bytes_b, &length_b) == ESP_OK;
    ESP_LOGI(TAG, "srp6a: B is %d bytes", length_b);
    esp_srp_free(handle);
    return ok && length_b > 0;
}

// The class-12 bootstrap needs an inner handler and a sink; these only count.
class NoInnerHandler : public obduck::bootstrap::InnerHandler {
public:
    std::size_t handle_inner(const uint8_t*, std::size_t, uint8_t*, std::size_t) override {
        return 0;
    }
};

class CountingFrameSink : public obduck::bootstrap::FrameSink {
public:
    void send_frame(const obduck::link::Address&, const uint8_t*, std::size_t) override {
        count = count + 1;
    }

    std::size_t count = 0;
};

NoInnerHandler g_no_inner_handler;
// About 10 KB of reassembly and answer buffers: static, never a task's stack.
obduck::bootstrap::BootstrapDevice g_bootstrap_device(g_no_inner_handler);

// Device C's V1 provisioning bootstrap (D-096): a window opened on a drawn code, which computes
// the SRP6a verifier through srp6a's wrapper, and its first DISCOVERY.
bool check_bootstrap() {
    obduck::bootstrap::WindowConfig config;
    config.session_id[0] = 1;
    obduck::srp6a::draw_code(esp_random, config.code);
    esp_fill_random(config.salt, sizeof(config.salt));
    config.discovery.device_role = 3;
    CountingFrameSink sink;
    const bool opened = g_bootstrap_device.open_window(config, 0);
    g_bootstrap_device.poll(0, sink);
    ESP_LOGI(TAG, "bootstrap: window %s, %u DISCOVERY frame(s)",
             obduck::bootstrap::device_state_name(g_bootstrap_device.state()), static_cast<unsigned>(sink.count));
    g_bootstrap_device.cancel();
    return opened && sink.count == 1;
}

// The V1 join proof (D-097): C's proof to A, verified by A's verifier, which promotes C and
// answers JOIN_ACCEPTED, and C's verdict on that answer.
bool check_join_proof() {
    using namespace obduck::join_proof;

    JoinFields fields;
    fields.prover_id[15] = 3;
    fields.verifier_id[15] = 1;
    fields.project_revision = 2;
    const obduck::pair_keys::PairRoot root = {};
    const DictionarySha256 dictionary = {};
    JoinProver prover;
    if (!prover.begin(VerifierRole::HUB, fields, root, &dictionary)) {
        return false;
    }
    JoinVerifier verifier(fields.project_id, fields.verifier_id, fields.verifier_boot_nonce, 1, dictionary,
                          BroadcastKey{});
    if (!verifier.add_member(MemberState::PENDING, fields.prover_id, fields.transaction_id, 2, root)) {
        return false;
    }
    uint8_t answer[MAX_BODY_BYTES] = {};
    const VerifierOutcome outcome =
        verifier.handle(fields.prover_id, prover.proof(), prover.proof_length(), answer, sizeof(answer));
    BroadcastKey key = {};
    const ProverVerdict verdict = prover.judge(answer, outcome.body_length, key);
    ESP_LOGI(TAG, "join_proof: promoted %d, verdict %s", outcome.promoted ? 1 : 0, prover_verdict_name(verdict));
    return outcome.promoted && verdict == ProverVerdict::ACCEPT;
}

bool check_beacon() {
    using namespace obduck::beacon;

    ProjectBeacon beacon;
    beacon.espnow_channel = 1;
    uint8_t body[PROJECT_BEACON_BYTES] = {};
    std::size_t length = 0;
    if (!encode_project_beacon(beacon, body, sizeof(body), length)) {
        return false;
    }
    ProjectBeacon decoded;
    const DecodeStatus status = decode_project_beacon(body, length, decoded);
    ESP_LOGI(TAG, "beacon: %u bytes, decode %s", static_cast<unsigned>(length), decode_status_name(status));
    return status == DecodeStatus::OK && decoded.espnow_channel == 1;
}

bool check_boot_identity() {
    using namespace obduck::boot_identity;

    CommandTarget target;
    BootNonce nonce = {};
    nonce[0] = 1;
    if (!target.begin_boot(nonce)) {
        return false;
    }
    const SenderId sender = {};
    CommandResult cached;
    const CommandVerdict verdict =
        target.evaluate(CommandClass::GET_STATUS, sender, ZERO_BOOT_NONCE, 1, cached);
    ESP_LOGI(TAG, "boot_identity: zero-nonce GetStatus %s", command_verdict_name(verdict));
    return verdict == CommandVerdict::ACCEPT_AND_EXECUTE;
}

bool check_usb_protocol() {
    using namespace obduck::usb_protocol;

    UsbHeader header;
    header.message_type = static_cast<uint16_t>(MessageType::GET_STATUS);
    header.flags = FLAG_REQUEST;
    header.request_id = 1;
    header.payload_length = 0;
    const std::size_t record_length =
        encode_record(header, nullptr, 0, g_usb_record, sizeof(g_usb_record));
    if (record_length == 0) {
        return false;
    }

    ReceiveOutcome outcome;
    for (std::size_t index = 0; index < record_length; index = index + 1) {
        outcome = g_receiver.push(g_usb_record[index]);
    }
    if (outcome.status != ReceiveStatus::RECORD) {
        return false;
    }

    CountingDigest digest;
    DispatcherConfig config;
    config.staging = &g_staging;
    config.digest = &digest;
    static Dispatcher dispatcher(config);

    PeerContext peer;
    peer.role = PeerRole::CONSOLE;
    const Dispatcher::Reply reply = dispatcher.handle(outcome, peer);
    ESP_LOGI(TAG, "usb_protocol: %u-byte GetStatus record, reply status %u",
             static_cast<unsigned>(record_length), static_cast<unsigned>(reply.status));
    return reply.has_record && reply.status == static_cast<uint32_t>(StatusCode::OK);
}

// usb_transport and product_stack. A session over a discarding output answers one record;
// product_stack::start() and the pump are only referenced, because actually starting them
// needs partitions and a USB stack this image does not have.
class DiscardingOutput : public obduck::usb_transport::ByteOutput {
public:
    bool queue(const uint8_t* bytes, std::size_t length) override {
        (void)bytes;
        total_ = total_ + length;
        return true;
    }
    void flush() override {}
    std::size_t total() const {
        return total_;
    }

private:
    std::size_t total_ = 0;
};

bool check_usb_transport() {
    using namespace obduck::usb_protocol;

    UsbHeader header;
    header.message_type = static_cast<uint16_t>(MessageType::GET_STATUS);
    header.flags = FLAG_REQUEST;
    header.request_id = 2;
    header.payload_length = 0;
    const std::size_t record_length =
        encode_record(header, nullptr, 0, g_usb_record, sizeof(g_usb_record));

    CountingDigest digest;
    DispatcherConfig config;
    config.staging = &g_staging;
    config.digest = &digest;
    static Dispatcher dispatcher(config);
    DiscardingOutput output;
    static obduck::usb_transport::ProductSession session(dispatcher, output);
    session.receive(g_usb_record, record_length);

    // Taking the addresses makes the linker resolve the pump and the stack without running them.
    volatile const void* product_start = reinterpret_cast<const void*>(&obduck::product_stack::start);
    (void)product_start;
    volatile const void* find_partitions =
        reinterpret_cast<const void*>(&obduck::provisioning_flash::find_partitions);
    (void)find_partitions;
    // A member function's address is not a data pointer, so it is kept as a member pointer:
    // converting it to const void* is a GCC extension that -Wpmf-conversions warns about.
    auto volatile pump_start = &ProductPumpHolder::start;
    (void)pump_start;

    ESP_LOGI(TAG, "usb_transport: session answered with %u bytes", static_cast<unsigned>(output.total()));
    return output.total() != 0;
}

bool check_nanopb() {
    obduck_usb_HelloRequest request = obduck_usb_HelloRequest_init_zero;
    request.console_protocol_major = 1;
    std::strncpy(request.console_version, "compile-check", sizeof(request.console_version) - 1);

    uint8_t buffer[obduck_usb_HelloRequest_size] = {};
    pb_ostream_t stream = pb_ostream_from_buffer(buffer, sizeof(buffer));
    const bool encoded = pb_encode(&stream, obduck_usb_HelloRequest_fields, &request);
    ESP_LOGI(TAG, "nanopb: HelloRequest encodes to %u bytes", static_cast<unsigned>(stream.bytes_written));
    return encoded && stream.bytes_written > 0;
}

bool check_gauge_ui() {
    using namespace obduck::gauge_ui;

    SignalDictionary dictionary;
    const ParseStatus parse_status = dictionary.parse(nullptr, 0);

    // Static: a format 2 view is about 3 KB and the interpreter, which copies a whole layout,
    // about 28 KB, too large for a task stack.
    static View view;
    view = View();
    add_widget(view, make_widget("engine_rpm", "rpm", WidgetKind::DIAL, 0.0f, 8000.0f));

    static LayoutInterpreter interpreter;
    interpreter.set_view(view);
    interpreter.set_dictionary(&dictionary);

    SignalSnapshot snapshot;
    RenderPlan plan;
    interpreter.evaluate(snapshot, 0, plan);

    PixelShift shift;
    shift.configure(DEFAULT_PIXEL_SHIFT_RADIUS, DEFAULT_PIXEL_SHIFT_PERIOD_MS);
    shift.advance(0);

    ESP_LOGI(TAG, "gauge_ui: empty dictionary %s, screen %s", parse_status_name(parse_status),
             screen_state_name(plan.screen));
    // Invariant 1 in one line: no dictionary, nothing rendered.
    return parse_status == ParseStatus::INVALID_ARGUMENT &&
           plan.screen == ScreenState::DICTIONARY_UPDATING;
}

// The bundle validator on the target: an empty payload decodes to format 0 and is refused as
// unsupported, which proves decode and the first rule run without a device to provision.
class RefuseAnyDictionary : public obduck::provisioning::DictionaryCheck {
public:
    bool is_canonical(const uint8_t*, std::size_t) const override {
        return false;
    }
};

// Two RAM slots, enough to prove the store compiles, links and round-trips on the target.
// The device's real storage is flash partitions; that is R3 work in fw_hub and fw_gauge.
class RamSlots : public obduck::provisioning::SlotStorage {
public:
    std::size_t slot_bytes() const override {
        return sizeof(bytes_[0]);
    }
    bool erase(uint8_t slot) override {
        if (slot >= 2) {
            return false;
        }
        std::memset(bytes_[slot], 0xFF, sizeof(bytes_[slot]));
        return true;
    }
    bool write(uint8_t slot, std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (slot >= 2 || offset > sizeof(bytes_[0]) || length > sizeof(bytes_[0]) - offset) {
            return false;
        }
        std::memcpy(bytes_[slot] + offset, data, length);
        return true;
    }
    bool read(uint8_t slot, std::size_t offset, uint8_t* out, std::size_t length) const override {
        if (slot >= 2 || offset > sizeof(bytes_[0]) || length > sizeof(bytes_[0]) - offset) {
            return false;
        }
        std::memcpy(out, bytes_[slot] + offset, length);
        return true;
    }

private:
    uint8_t bytes_[2][256] = {};
};

RamSlots g_slots;
uint8_t g_store_work[256] = {};

bool check_provisioning() {
    using obduck::provisioning::BundleError;
    const RefuseAnyDictionary dictionary;
    const obduck::provisioning::BundleExpectation expected;
    const uint8_t empty[1] = {0};
    const obduck::provisioning::BundleValidation result =
        obduck::provisioning::validate_bundle(empty, 0, expected, dictionary, g_bundle);
    ESP_LOGI(TAG, "provisioning: empty bundle %s",
             obduck::provisioning::bundle_error_name(result.error));

    g_slots.erase(0);
    g_slots.erase(1);
    obduck::provisioning::ConfigStore store(g_slots, g_store_work, sizeof(g_store_work));
    store.recover();
    const uint8_t config[] = {1, 2, 3, 4};
    const bool committed =
        store.commit(config, sizeof(config), 7) == obduck::provisioning::StoreError::OK;
    obduck::provisioning::ConfigStore rebooted(g_slots, g_store_work, sizeof(g_store_work));
    rebooted.recover();
    ESP_LOGI(TAG, "provisioning: store commit %s, revision after reboot %u",
             committed ? "OK" : "FAILED", static_cast<unsigned>(rebooted.active_revision()));

    // The commit-path activator: an empty staged bundle decodes to format 0 and is refused.
    obduck::provisioning::DeviceIdentity identity;
    identity.role = 3;
    identity.hardware = "compile-check";
    obduck::provisioning::UsbBundleActivator activator(rebooted, dictionary, identity,
                                                       g_store_work, sizeof(g_store_work),
                                                       g_bundle);
    obduck::usb_protocol::BundleManifest manifest;
    const uint8_t id[16] = {1};
    manifest.target_device_id.assign(id, sizeof(id));
    manifest.project_id.assign(id, sizeof(id));
    const obduck::usb_protocol::ActivationResult activation = activator.activate(g_staging, 0, manifest);
    ESP_LOGI(TAG, "provisioning: activator on an empty bundle: %s", activation.reason);

    return result.error == BundleError::FORMAT_UNSUPPORTED && committed &&
           rebooted.active_revision() == 7 && !activation.activated;
}

// radio_session over a link that keeps the last frame: one RT frame sent by one session and
// authenticated and decoded by another, the whole product path short of a radio.
class LastFrameLink : public obduck::link::Link {
public:
    const obduck::link::Address& local_address() const override {
        return address_;
    }
    obduck::link::Status send(const obduck::link::Address& destination, const uint8_t* payload,
                              std::size_t length) override {
        frame.destination = destination;
        frame.source = address_;
        frame.length = length;
        std::memcpy(frame.payload.data(), payload, length);
        return obduck::link::Status::OK;
    }
    void set_receive_handler(obduck::link::ReceiveHandler, void*) override {}

    obduck::link::Frame frame;

private:
    obduck::link::Address address_ = {};
};

class RamEpochCell : public obduck::epoch_store::EpochCell {
public:
    obduck::epoch_store::CellRead read(uint16_t& value_out) override {
        if (!has_value_) {
            return obduck::epoch_store::CellRead::ABSENT;
        }
        value_out = value_;
        return obduck::epoch_store::CellRead::VALUE;
    }
    bool write(uint16_t value) override {
        value_ = value;
        has_value_ = true;
        return true;
    }

private:
    bool has_value_ = false;
    uint16_t value_ = 0;
};

LastFrameLink g_rt_sender_link;
LastFrameLink g_rt_receiver_link;
RamEpochCell g_rt_sender_cell;
RamEpochCell g_rt_receiver_cell;
obduck::epoch_store::CellEpochStore g_rt_sender_store(g_rt_sender_cell);
obduck::epoch_store::CellEpochStore g_rt_receiver_store(g_rt_receiver_cell);
obduck::wire::NonceSequencer g_rt_sender_sequencer;
obduck::wire::NonceSequencer g_rt_receiver_sequencer;
obduck::radio_session::RadioSession g_rt_sender(g_rt_sender_link, g_rt_sender_sequencer);
obduck::radio_session::RadioSession g_rt_receiver(g_rt_receiver_link, g_rt_receiver_sequencer);

bool check_radio_session() {
    using namespace obduck::radio_session;
    if (g_rt_sender_sequencer.begin_boot(g_rt_sender_store) != obduck::wire::SequencerStatus::OK ||
        g_rt_receiver_sequencer.begin_boot(g_rt_receiver_store) != obduck::wire::SequencerStatus::OK) {
        return false;
    }
    SessionConfig config;
    config.own_address = 1;
    g_rt_sender.configure(config);
    config.own_address = 0x10;
    g_rt_receiver.configure(config);

    obduck::wire::RtBodyHeader header;
    obduck::wire::RtGroup group;
    group.present = 0x0001;
    group.values[0] = 1.5f;
    const SendStatus sent = g_rt_sender.send_rt(header, &group, 1);
    g_rt_receiver.receive(g_rt_sender_link.frame);
    ESP_LOGI(TAG, "radio_session: send %s, %u accepted, epoch store %s", send_status_name(sent),
             static_cast<unsigned>(g_rt_receiver.counters().accepted_rt),
             obduck::epoch_store::store_refusal_name(g_rt_sender_store.last_refusal()));
    return sent == SendStatus::OK && g_rt_receiver.counters().accepted_rt == 1;
}

// Step 4b: the Hub's simulated publisher, and the Bridge's receiver building an event from a
// dictionary that never parsed, which must carry no signal at all (invariant 1).
obduck::gauge_ui::SignalDictionary g_bridge_dictionary;
obduck::bridge_rx::BridgeReceiver g_bridge_receiver(g_bridge_dictionary, nullptr);
obduck::usb_protocol::TelemetryEvent g_event;

bool check_step_4b() {
    obduck::rt_publisher::TopicPlan plan;
    plan.topic_id = 1;
    plan.group_count = 1;
    plan.groups[0].members = 0x0001;
    plan.groups[0].period_ms = 20;
    obduck::rt_publisher::SimulatedTopic source;
    if (!source.attach(plan)) {
        return false;
    }
    obduck::wire::RtGroup groups[obduck::rt_publisher::MAX_GROUPS];
    const std::size_t count = source.sample(0, groups, obduck::rt_publisher::MAX_GROUPS);
    obduck::rt_publisher::TopicPlan refused;
    const obduck::product_stack::PlanStatus status =
        obduck::product_stack::topic_plan_from_dictionary(g_rt_body, 0, refused);
    g_bridge_receiver.build_event(0, g_event);
    ESP_LOGI(TAG, "rt_publisher: %u group(s) due; topic plan from nothing: %s; bridge_rx: %u signal(s)",
             static_cast<unsigned>(count), obduck::product_stack::plan_status_name(status),
             static_cast<unsigned>(g_event.signal_count));
    return count == 1 && status != obduck::product_stack::PlanStatus::OK && g_event.signal_count == 0;
}

// A fixed draw: nothing here is sealed for anyone, and the device's RNG is the firmware's to
// supply.
class FixedRandom : public obduck::e2e_envelope::RandomSource {
public:
    bool fill(uint8_t* out, std::size_t length) override {
        std::memset(out, 0x5A, length);
        return true;
    }
};

class IdleRuntime : public obduck::hub_admin::RuntimeDomain {
public:
    uint32_t state_revision() const override {
        return 1;
    }
    void fill_status(obduck_ctl_StatusReport& report) override {
        report.streaming = false;
    }
    obduck::hub_admin::RuntimeOutcome execute(const obduck_ctl_CommandRequest& request) override {
        (void)request;
        return obduck::hub_admin::RuntimeOutcome();
    }
};

FixedRandom g_envelope_random;
IdleRuntime g_idle_runtime;
obduck::e2e_envelope::Answer g_envelope_answer;

// e2e_envelope and hub_admin: an envelope for another project is refused before it opens, and
// the Hub draws a challenge for one it can open.
bool check_hub_admin() {
    using namespace obduck;

    e2e_envelope::Id project = {};
    project.fill(0x01);
    e2e_envelope::Id hub = {};
    hub.fill(0x02);
    e2e_envelope::RootKey admin_key = {};
    admin_key.fill(0x60);
    hub_admin::AdminKeys keys;
    if (!hub_admin::derive_admin_keys(admin_key, project, hub, keys)) {
        return false;
    }
    static hub_admin::HubAdmin admin(project, hub, keys, g_idle_runtime, g_envelope_random,
                                     g_envelope_random);
    e2e_envelope::BootNonce boot = {};
    boot.fill(0xB0);
    admin.boot(boot);

    e2e_envelope::Header header;
    header.purpose = static_cast<uint8_t>(e2e_envelope::Purpose::ROSTER);
    header.direction = static_cast<uint8_t>(e2e_envelope::Direction::CONSOLE_TO_TARGET);
    header.kind = e2e_envelope::KIND_ADMIN_CHALLENGE_REQUEST;
    header.project_id = project;
    header.target_id = hub;
    uint8_t request[e2e_envelope::MIN_ENVELOPE_BYTES] = {};
    const std::size_t length = e2e_envelope::seal(keys.roster_c2h, header, nullptr, 0, request,
                                                  sizeof(request));
    admin.receive(request, length, 1000000, g_envelope_answer);
    const bool challenged = g_envelope_answer.kind == e2e_envelope::AnswerKind::SEALED;

    request[8] = static_cast<uint8_t>(request[8] ^ 1);
    admin.receive(request, length, 1000001, g_envelope_answer);
    const bool refused = g_envelope_answer.kind == e2e_envelope::AnswerKind::PLAIN_RESULT;
    ESP_LOGI(TAG, "hub_admin: challenge %s, another project %s", challenged ? "sealed" : "missing",
             refused ? "refused" : "accepted");
    keys.wipe();
    return challenged && refused;
}

// gauge_management: a Gauge draws a management challenge for an envelope sealed under its own
// key, and refuses one sealed under its device -> Console key.
bool check_gauge_management() {
    using namespace obduck;

    e2e_envelope::Id project = {};
    project.fill(0x01);
    e2e_envelope::Id gauge = {};
    gauge.fill(0x03);
    e2e_envelope::RootKey root = {};
    root.fill(0xA0);
    gauge_management::ManagementKeys keys;
    if (!gauge_management::derive_management_keys(root, project, gauge, keys)) {
        return false;
    }
    static gauge_management::GaugeManagement management(project, gauge, keys, g_envelope_random,
                                                        g_envelope_random);
    e2e_envelope::BootNonce boot = {};
    boot.fill(0x30);
    management.boot(boot);

    e2e_envelope::Header header;
    header.purpose = static_cast<uint8_t>(e2e_envelope::Purpose::MANAGEMENT);
    header.direction = static_cast<uint8_t>(e2e_envelope::Direction::CONSOLE_TO_TARGET);
    header.kind = e2e_envelope::KIND_MANAGEMENT_CHALLENGE_REQUEST;
    header.project_id = project;
    header.target_id = gauge;
    uint8_t request[e2e_envelope::MIN_ENVELOPE_BYTES] = {};
    std::size_t length = e2e_envelope::seal(keys.console_to_device, header, nullptr, 0, request,
                                            sizeof(request));
    management.receive(request, length, 1000000, g_envelope_answer);
    const bool challenged = g_envelope_answer.kind == e2e_envelope::AnswerKind::SEALED;

    length = e2e_envelope::seal(keys.device_to_console, header, nullptr, 0, request,
                                sizeof(request));
    management.receive(request, length, 1000001, g_envelope_answer);
    const bool refused = g_envelope_answer.kind == e2e_envelope::AnswerKind::PLAIN_RESULT;
    ESP_LOGI(TAG, "gauge_management: challenge %s, the wrong key %s",
             challenged ? "sealed" : "missing", refused ? "refused" : "accepted");
    keys.wipe();
    return challenged && refused;
}

// Device-only components: referenced so the linker resolves them, not run, because they
// need NVS and Wi-Fi initialised.
bool check_device_radio() {
    volatile auto start = &obduck::link_espnow::EspNowLink::start;
    (void)start;
    volatile auto receive_start = &obduck::link_espnow::EspNowReceiveLink::start;
    (void)receive_start;
    volatile auto open = &obduck::epoch_store_nvs::NvsEpochCell::open;
    (void)open;
    ESP_LOGI(TAG, "link_espnow (both links), epoch_store_nvs: linked");
    return true;
}

struct Check {
    const char* name;
    bool (*function)();
};

const Check CHECKS[] = {
    {"link", check_link},
    {"crypto", check_crypto},
    {"wire", check_wire},
    {"pair_keys", check_pair_keys},
    {"srp6a", check_srp6a},
    {"bootstrap", check_bootstrap},
    {"join_proof", check_join_proof},
    {"beacon", check_beacon},
    {"boot_identity", check_boot_identity},
    {"usb_protocol", check_usb_protocol},
    {"usb_transport", check_usb_transport},
    {"nanopb", check_nanopb},
    {"gauge_ui", check_gauge_ui},
    {"provisioning", check_provisioning},
    {"radio_session", check_radio_session},
    {"step_4b", check_step_4b},
    {"hub_admin", check_hub_admin},
    {"gauge_management", check_gauge_management},
    {"device_radio", check_device_radio},
};

}  // namespace

extern "C" void app_main(void) {
    std::size_t passed = 0;
    const std::size_t total = sizeof(CHECKS) / sizeof(CHECKS[0]);
    for (std::size_t index = 0; index < total; index = index + 1) {
        if (CHECKS[index].function()) {
            passed = passed + 1;
        } else {
            ESP_LOGE(TAG, "%s: round trip failed", CHECKS[index].name);
        }
    }
    ESP_LOGI(TAG, "compile check: %u of %u shared components linked and exercised",
             static_cast<unsigned>(passed), static_cast<unsigned>(total));
}
