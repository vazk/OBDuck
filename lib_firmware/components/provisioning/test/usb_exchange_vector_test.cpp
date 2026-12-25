// G2 items 4 to 6 on the firmware endpoint: schema/testvectors/usb_exchanges_v1.json.
//
// docs/17 § Required vectors: the firmware and the Console pass the same applicable vectors,
// because they are the two product-USB endpoints (D-051). This is the firmware's runner for
// the exchange corpus. Every scenario whose `endpoints` include firmware runs, step by step,
// against one Hub built the way product_stack::start() builds it: the real dispatcher, the
// real flash staging store over simulated NOR flash, real SHA-256 through
// BufferedSha256Digest, and the real activator, validator and configuration store, configured
// with the fixture's identity and limits. A reboot rebuilds every one of those from the same
// simulated flash, as a power cycle does. A reconnect is the dispatcher's connection_reset(),
// which is what the product session calls when the line state changes.
//
// How a step is read is the corpus's own `how_to_run` and `comparison`;
// tools/tests/test_exchange_vector.py replays the same file through a model written from
// docs/17 and shows the same reading. A request is built from the step's header, type,
// request ID and payload, and pushed byte by byte through a RecordReceiver. Its answer must
// carry the header every response carries, then meet `expect`: the outcome, the status and
// detail code where stated, the listed fields and no others, a replay byte for byte, either
// answer of an `any_of`. Then `state_after` is read from the target itself: the active
// revision from what a reboot would recover from the configuration slots, staging from what
// the staging flash records, and the subscription from the dispatcher.
//
// It lives in provisioning rather than usb_protocol because it needs the activator, and
// usb_protocol never depends on provisioning.

#include "obduck/provisioning/buffered_digest.hpp"
#include "obduck/provisioning/config_store.hpp"
#include "obduck/provisioning/device_state.hpp"
#include "obduck/provisioning/staging_store.hpp"
#include "obduck/provisioning/usb_activator.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"
#include "provisioning_test_support.hpp"

#include <cstdio>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace obduck::provisioning;
using namespace obduck::provisioning::test_support;
using namespace obduck::usb_protocol;
using obduck::vectors::JsonValue;
using obduck::vectors::hex_from_bytes;

namespace {

const char* const CORPUS = "usb_exchanges_v1.json";

const JsonValue& corpus() {
    static const JsonValue document = obduck::vectors::load_vector(CORPUS);
    return document;
}

std::string number_text(uint64_t value) {
    return std::to_string(static_cast<unsigned long long>(value));
}

// --- the fixture --------------------------------------------------------------------------

struct Fixture {
    uint32_t device_kind = 0;
    std::vector<uint8_t> device_id;
    std::string hardware;
    std::vector<uint8_t> factory_mac;
    uint32_t max_bundle_bytes = 0;
    std::vector<uint8_t> active_bundle;
    uint32_t active_revision = 0;
};

Fixture read_fixture(const JsonValue& document) {
    const JsonValue& fixture = document.at("fixture");
    const JsonValue& target = fixture.at("target");
    Fixture out;
    out.device_kind = static_cast<uint32_t>(target.at("device_kind").as_uint64());
    out.device_id = target.at("device_id_hex").as_bytes_from_hex();
    out.hardware = target.at("hardware").as_string();
    out.factory_mac = target.at("factory_wifi_mac_hex").as_bytes_from_hex();
    out.max_bundle_bytes =
        static_cast<uint32_t>(target.at("limits").at("max_bundle_bytes").as_uint64());
    const JsonValue& active = fixture.at("active_at_start");
    const JsonValue& bundle = fixture.at("bundles").at(active.at("bundle").as_string());
    out.active_bundle = bundle.at("encoded_hex").as_bytes_from_hex();
    out.active_revision = static_cast<uint32_t>(active.at("project_revision").as_uint64());
    return out;
}

// --- the target ---------------------------------------------------------------------------

// What survives a power cut: the two configuration slots and the staging partition, sized as
// fw_hub's partition table sizes them for a bundle of the fixture's maximum.
struct Flash {
    PowerBudget power;
    SimFlash slot_flash;
    SimSlots slots;
    SimFlash staging_flash;

    explicit Flash(std::size_t max_bundle_bytes)
        : slot_flash(2 * SLOT_BYTES, power),
          slots(slot_flash),
          staging_flash(FLASH_SECTOR * (STAGING_METADATA_SECTORS +
                                        (max_bundle_bytes + FLASH_SECTOR - 1) / FLASH_SECTOR),
                        power) {}
};

// One boot of the Hub: what product_stack::start() builds from flash at power-on.
class Boot {
public:
    Boot(const Fixture& fixture, Flash& flash, uint8_t boot_number)
        : store_work_(SLOT_HEADER_BYTES + fixture.max_bundle_bytes, 0),
          bundle_buffer_(fixture.max_bundle_bytes, 0),
          digest_buffer_(fixture.max_bundle_bytes, 0),
          store_(flash.slots, store_work_.data(), store_work_.size()),
          staging_(flash.staging_flash, fixture.max_bundle_bytes),
          digest_(digest_buffer_.data(), digest_buffer_.size()),
          activator_(store_, dictionary_, identity(fixture), bundle_buffer_.data(),
                     bundle_buffer_.size(), decoded_) {
        store_.recover();
        staging_.boot();

        DeviceState state;
        state.kind = fixture.device_kind;
        state.hardware_revision.assign(fixture.hardware.c_str());
        state.firmware_version.assign("exchange-vector-test");
        state.factory_wifi_mac.assign(fixture.factory_mac.data(), fixture.factory_mac.size());
        uint8_t nonce[16];
        fill_pattern(nonce, sizeof(nonce), static_cast<uint8_t>(0x90 + boot_number));
        state.boot_nonce.assign(nonce, sizeof(nonce));
        configured_ = load_active_configuration(store_, dictionary_, identity(fixture),
                                                bundle_buffer_.data(), bundle_buffer_.size(),
                                                decoded_, state);

        DispatcherConfig config;
        config.origin = TransportOrigin::LOCAL_USB;
        config.device = state;
        config.staging = &staging_;
        config.digest = &digest_;
        config.activator = &activator_;
        dispatcher_.reset(new Dispatcher(config));
    }

    bool configured() const {
        return configured_;
    }

    Dispatcher& dispatcher() {
        return *dispatcher_;
    }

    const FlashStagingStore& staging() const {
        return staging_;
    }

private:
    static DeviceIdentity identity(const Fixture& fixture) {
        DeviceIdentity hub;
        hub.role = obduck_ctl_DeviceRole_DEVICE_ROLE_HUB;
        hub.hardware = fixture.hardware.c_str();
        return hub;
    }

    std::vector<uint8_t> store_work_;
    std::vector<uint8_t> bundle_buffer_;
    std::vector<uint8_t> digest_buffer_;
    Bundle decoded_ = obduck_provisioning_ProvisioningBundle_init_zero;
    GaugeDictionaryCheck dictionary_;
    ConfigStore store_;
    FlashStagingStore staging_;
    BufferedSha256Digest digest_;
    UsbBundleActivator activator_;
    std::unique_ptr<Dispatcher> dispatcher_;
    bool configured_ = false;
};

// The fixture's Hub: B7 active, staging empty, freshly booted, one connection open.
class Target {
public:
    explicit Target(const Fixture& fixture) : fixture_(fixture), flash_(fixture.max_bundle_bytes) {
        // "by writing its active slot directly" (fixture.active_at_start).
        std::vector<uint8_t> work(SLOT_HEADER_BYTES + fixture.max_bundle_bytes, 0);
        ConfigStore installer(flash_.slots, work.data(), work.size());
        installer.recover();
        installed_ = installer.commit(fixture.active_bundle.data(), fixture.active_bundle.size(),
                                      fixture.active_revision) == StoreError::OK;
        boot_.reset(new Boot(fixture_, flash_, 0));
    }

    // Everything the fixture says the target is, before the first step.
    std::string setup_problem() {
        if (!installed_) {
            return "the active bundle could not be installed";
        }
        if (!boot_->configured()) {
            return "the Hub refused its active configuration at boot";
        }
        const DeviceState& device = dispatcher().device();
        if (hex_from_bytes(device.device_id.data(), device.device_id.length()) !=
            hex_from_bytes(fixture_.device_id)) {
            return "the active configuration does not carry the fixture's device ID";
        }
        if (boot_->staging().capacity() != fixture_.max_bundle_bytes ||
            device.max_bundle_bytes != fixture_.max_bundle_bytes) {
            return "the target does not advertise the fixture's max_bundle_bytes";
        }
        return "";
    }

    void reconnect() {
        dispatcher().connection_reset();
    }

    void reboot() {
        boots_ = static_cast<uint8_t>(boots_ + 1);
        boot_.reset();
        boot_.reset(new Boot(fixture_, flash_, boots_));
    }

    Dispatcher& dispatcher() {
        return boot_->dispatcher();
    }

    const FlashStagingStore& staging() const {
        return boot_->staging();
    }

    // The active revision a reboot would find in the configuration slots.
    uint32_t persisted_revision() {
        std::vector<uint8_t> work(SLOT_HEADER_BYTES + fixture_.max_bundle_bytes, 0);
        ConfigStore probe(flash_.slots, work.data(), work.size());
        probe.recover();
        return probe.has_active() ? probe.active_revision() : 0;
    }

private:
    const Fixture& fixture_;
    Flash flash_;
    std::unique_ptr<Boot> boot_;
    uint8_t boots_ = 0;
    bool installed_ = false;
};

// --- one exchange -------------------------------------------------------------------------

struct Answer {
    bool present = false;
    bool framed = false;           // the reply is exactly one valid record
    std::vector<uint8_t> record;   // the reply as sent, delimiter included
    UsbHeader header;
    std::vector<uint8_t> payload;
};

// One request record from a step (`how_to_run.ops.request`), through the receiver byte by
// byte and into the dispatcher, as the product session feeds it.
Answer send(Dispatcher& dispatcher, const JsonValue& step) {
    const std::vector<uint8_t> payload = step.at("request").at("payload_hex").as_bytes_from_hex();
    UsbHeader header;
    header.major = static_cast<uint8_t>(step.at("header").at("major").as_uint64());
    header.minor = static_cast<uint8_t>(step.at("header").at("minor").as_uint64());
    header.message_type = static_cast<uint16_t>(step.at("message_type").as_uint64());
    header.flags = FLAG_REQUEST;
    header.request_id = static_cast<uint32_t>(step.at("request_id").as_uint64());
    header.payload_length = static_cast<uint32_t>(payload.size());
    std::vector<uint8_t> wire(MAX_WIRE_RECORD_SIZE, 0);
    wire.resize(encode_record(header, payload.empty() ? nullptr : payload.data(), payload.size(),
                              wire.data(), wire.size()));

    RecordReceiver receiver;
    ReceiveOutcome request;
    for (const uint8_t byte : wire) {
        const ReceiveOutcome outcome = receiver.push(byte);
        if (outcome.status != ReceiveStatus::NEED_MORE) {
            request = outcome;
        }
    }
    PeerContext console;
    console.role = PeerRole::CONSOLE;
    console.transport_authenticated = true;
    const Dispatcher::Reply reply = dispatcher.handle(request, console);

    Answer answer;
    if (!reply.has_record) {
        return answer;
    }
    answer.present = true;
    answer.record.assign(reply.record, reply.record + reply.record_length);
    RecordReceiver reply_receiver;
    std::size_t records = 0;
    for (const uint8_t byte : answer.record) {
        const ReceiveOutcome outcome = reply_receiver.push(byte);
        if (outcome.status == ReceiveStatus::NEED_MORE) {
            continue;
        }
        records = records + 1;
        if (outcome.status == ReceiveStatus::RECORD) {
            answer.header = outcome.validation.header;
            answer.payload.assign(outcome.validation.payload,
                                  outcome.validation.payload + outcome.validation.payload_length);
            answer.framed = true;
        }
    }
    answer.framed = answer.framed && records == 1;
    return answer;
}

// --- comparison ---------------------------------------------------------------------------

// The fields an expectation lists, compared exactly, and only those (`comparison.fields`). A
// listed field with no comparison here is itself a failure: skipped, it would look exactly
// like a field that matched.
class FieldCheck {
public:
    FieldCheck(const JsonValue& expected, const std::string& path, std::string& errors)
        : expected_(expected), path_(path), errors_(errors) {}

    void number(const char* name, uint64_t actual) {
        if (!take(name)) {
            return;
        }
        const JsonValue& value = expected_.at(name);
        if (value.kind() == JsonValue::Kind::OBJECT) {
            // {"at_most": n} is met by any value from 0 to n.
            const uint64_t limit = value.at("at_most").as_uint64();
            if (value.size() != 1 || actual > limit) {
                fail(name, number_text(actual) + " is not at most " + number_text(limit));
            }
            return;
        }
        if (actual != value.as_uint64()) {
            fail(name, number_text(actual) + ", expected " + number_text(value.as_uint64()));
        }
    }

    void flag(const char* name, bool actual) {
        if (take(name) && actual != expected_.at(name).as_boolean()) {
            fail(name, actual ? "true, expected false" : "false, expected true");
        }
    }

    // A `_hex` field: bytes compared as hex, where empty means absent.
    template <std::size_t CAPACITY>
    void bytes(const char* name, const pb::BoundedBytes<CAPACITY>& actual) {
        if (!take(name)) {
            return;
        }
        const std::string got = hex_from_bytes(actual.data(), actual.length());
        const std::string& want = expected_.at(name).as_string();
        if (got != want) {
            fail(name, "'" + got + "', expected '" + want + "'");
        }
    }

    // A nested message's expectation, or nullptr when the field is not listed.
    const JsonValue* message(const char* name) {
        return take(name) ? &expected_.at(name) : nullptr;
    }

    std::string child(const char* name) const {
        return path_ + "." + name;
    }

    void finish() {
        if (taken_ != expected_.size()) {
            errors_ += path_ + " lists a field this runner does not compare; ";
        }
    }

private:
    bool take(const char* name) {
        if (!expected_.has(name)) {
            return false;
        }
        taken_ = taken_ + 1;
        return true;
    }

    void fail(const char* name, const std::string& detail) {
        errors_ += path_ + "." + name + " is " + detail + "; ";
    }

    const JsonValue& expected_;
    std::string path_;
    std::string& errors_;
    std::size_t taken_ = 0;
};

void compare_range(const JsonValue& expected, const ProtocolRange& actual,
                   const std::string& path, std::string& errors) {
    FieldCheck check(expected, path, errors);
    check.number("min_major", actual.min_major);
    check.number("max_major", actual.max_major);
    check.number("max_minor", actual.max_minor);
    check.finish();
}

void compare_limits(const JsonValue& expected, const SizeLimits& actual, const std::string& path,
                    std::string& errors) {
    FieldCheck check(expected, path, errors);
    check.number("max_record_payload", actual.max_record_payload);
    check.number("max_provision_chunk", actual.max_provision_chunk);
    check.number("max_bundle_bytes", actual.max_bundle_bytes);
    check.number("max_pipelined_requests", actual.max_pipelined_requests);
    check.number("max_telemetry_signals", actual.max_telemetry_signals);
    check.finish();
}

void compare_report(const JsonValue& expected, const StatusReport& actual,
                    const std::string& path, std::string& errors) {
    FieldCheck check(expected, path, errors);
    check.bytes("project_id_hex", actual.project_id);
    check.bytes("hub_device_id_hex", actual.hub_device_id);
    check.number("project_revision", actual.project_revision);
    check.number("state_revision", actual.state_revision);
    check.bytes("boot_nonce_hex", actual.boot_nonce);
    check.number("can_mode", actual.can_mode);
    check.flag("streaming", actual.streaming);
    check.flag("logging", actual.logging);
    check.flag("storage_fault", actual.storage_fault);
    check.flag("configuration_fault", actual.configuration_fault);
    check.bytes("dictionary_sha256_hex", actual.dictionary_sha256);
    check.number("last_error", actual.last_error);
    check.number("uptime_us", actual.uptime_us);
    check.finish();
}

// The listed fields of a response payload, decoded as the message its type names.
void compare_fields(uint16_t message_type, const JsonValue& expected,
                    const std::vector<uint8_t>& payload, std::string& errors) {
    const uint8_t* data = payload.data();
    const std::size_t length = payload.size();
    const std::string path = "fields";
    FieldCheck check(expected, path, errors);
    bool decoded = false;
    switch (static_cast<MessageType>(message_type)) {
        case MessageType::HELLO: {
            HelloResponse message;
            decoded = decode_hello_response(data, length, message);
            check.number("device_kind", message.device_kind);
            if (const JsonValue* range = check.message("supported")) {
                compare_range(*range, message.supported, check.child("supported"), errors);
            }
            check.number("provisioning_state", message.provisioning_state);
            check.bytes("factory_wifi_mac_hex", message.factory_wifi_mac);
            check.bytes("device_id_hex", message.device_id);
            check.bytes("project_id_hex", message.project_id);
            check.number("project_revision", message.project_revision);
            if (const JsonValue* limits = check.message("limits")) {
                compare_limits(*limits, message.limits, check.child("limits"), errors);
            }
            check.bytes("pending_transaction_id_hex", message.pending_transaction_id);
            break;
        }
        case MessageType::GET_STATUS: {
            GetStatusResponse message;
            decoded = decode_get_status_response(data, length, message);
            if (const JsonValue* report = check.message("report")) {
                compare_report(*report, message.report, check.child("report"), errors);
            }
            check.flag("telemetry_subscription_active", message.telemetry_subscription_active);
            check.flag("log_read_session_active", message.log_read_session_active);
            check.number("provisioning_state", message.provisioning_state);
            check.bytes("pending_transaction_id_hex", message.pending_transaction_id);
            break;
        }
        case MessageType::BEGIN_PROVISION: {
            BeginProvisionResponse message;
            decoded = decode_begin_provision_response(data, length, message);
            check.bytes("transaction_id_hex", message.transaction_id);
            check.number("next_offset", message.next_offset);
            check.number("max_chunk_bytes", message.max_chunk_bytes);
            check.flag("resumed", message.resumed);
            break;
        }
        case MessageType::WRITE_PROVISION_CHUNK: {
            WriteProvisionChunkResponse message;
            decoded = decode_write_provision_chunk_response(data, length, message);
            check.number("next_offset", message.next_offset);
            check.flag("duplicate_accepted", message.duplicate_accepted);
            break;
        }
        case MessageType::GET_PROVISION_STATUS: {
            GetProvisionStatusResponse message;
            decoded = decode_get_provision_status_response(data, length, message);
            check.flag("transaction_active", message.transaction_active);
            check.bytes("transaction_id_hex", message.transaction_id);
            check.bytes("manifest_sha256_hex", message.manifest_sha256);
            check.number("next_offset", message.next_offset);
            check.number("declared_size", message.declared_size);
            break;
        }
        case MessageType::COMMIT_PROVISION: {
            CommitProvisionResponse message;
            decoded = decode_commit_provision_response(data, length, message);
            check.number("activated_project_revision", message.activated_project_revision);
            check.flag("reboot_required", message.reboot_required);
            check.flag("already_active", message.already_active);
            break;
        }
        case MessageType::ABORT_PROVISION: {
            AbortProvisionResponse message;
            decoded = decode_abort_provision_response(data, length, message);
            check.flag("staging_cleared", message.staging_cleared);
            break;
        }
        case MessageType::SUBSCRIBE_TELEMETRY: {
            SubscribeTelemetryResponse message;
            decoded = decode_subscribe_telemetry_response(data, length, message);
            check.number("granted_hz", message.granted_hz);
            check.bytes("dictionary_sha256_hex", message.dictionary_sha256);
            check.number("max_signals_per_event", message.max_signals_per_event);
            break;
        }
        case MessageType::UNSUBSCRIBE_TELEMETRY: {
            UnsubscribeTelemetryResponse message;
            decoded = decode_unsubscribe_telemetry_response(data, length, message);
            check.flag("was_subscribed", message.was_subscribed);
            break;
        }
        default:
            errors += "fields listed for a type this runner does not decode; ";
            return;
    }
    if (!decoded) {
        errors += "the response payload does not decode as its type's response; ";
        return;
    }
    check.finish();
}

// How many of `keys` the object holds. Equal to its size when it holds no key besides them.
std::size_t known_keys(const JsonValue& object, std::initializer_list<const char*> keys) {
    std::size_t found = 0;
    for (const char* key : keys) {
        if (object.has(key)) {
            found = found + 1;
        }
    }
    return found;
}

using Recorded = std::map<std::string, std::vector<uint8_t>>;

// D-090 part 4: a refusal carries the preamble alone. True when every top-level field of the
// payload is field 1. A payload that does not parse is false.
bool carries_field_one_only(const std::vector<uint8_t>& payload) {
    std::size_t position = 0;
    const auto varint = [&payload, &position](uint64_t& out) {
        out = 0;
        for (unsigned shift = 0; shift < 64 && position < payload.size(); shift += 7) {
            const uint8_t byte = payload[position];
            position = position + 1;
            out |= static_cast<uint64_t>(byte & 0x7f) << shift;
            if ((byte & 0x80) == 0) {
                return true;
            }
        }
        return false;
    };
    while (position < payload.size()) {
        uint64_t key = 0;
        uint64_t length = 0;
        if (!varint(key) || (key >> 3) != 1 || (key & 7) != 2 || !varint(length) ||
            length > payload.size() - position) {
            return false;
        }
        position = position + static_cast<std::size_t>(length);
    }
    return true;
}

// One answer the documents allow. Empty when `got` meets it.
std::string compare_answer(const JsonValue& answer, const JsonValue& step, const Answer& got,
                           const Recorded& recorded) {
    // `state_after` and `basis` sit beside a single answer; the caller reads those.
    if (known_keys(answer, {"response", "same_response_as", "outcome", "status", "status_name",
                            "detail_code", "detail_name", "not_fixed", "fields", "state_after",
                            "basis"}) != answer.size()) {
        return "the expectation holds a key this runner does not read; ";
    }
    if (answer.has("response")) {
        // {"response": "none"}: the record is discarded and no response record is sent.
        if (answer.at("response").as_string() != "none") {
            return "an unknown response expectation; ";
        }
        return got.present ? "a response was sent where the record must be discarded; " : "";
    }
    if (!got.present) {
        return "no response; ";
    }
    if (!got.framed) {
        return "the response is not exactly one valid record; ";
    }

    // `how_to_run.responses`: the request's type and ID, flag RESPONSE only, and the device's
    // own version 1.0 whatever the request carried.
    std::string errors;
    if (got.header.message_type != step.at("message_type").as_uint64()) {
        errors += "the response names another message type; ";
    }
    if (got.header.request_id != step.at("request_id").as_uint64()) {
        errors += "the response carries another request ID; ";
    }
    if (got.header.flags != FLAG_RESPONSE) {
        errors += "the response flags are not RESPONSE alone; ";
    }
    if (got.header.major != 1 || got.header.minor != 0) {
        errors += "the response header is not version 1.0; ";
    }

    if (answer.has("same_response_as")) {
        const std::string& name = answer.at("same_response_as").as_string();
        const auto found = recorded.find(name);
        if (found == recorded.end()) {
            errors += "no response was recorded at " + name + "; ";
        } else if (found->second != got.record) {
            errors += "not byte for byte the response recorded at " + name + "; ";
        }
        return errors;
    }

    ResponseStatus preamble;
    if (!decode_response_preamble(got.payload.data(), got.payload.size(), preamble)) {
        return errors + "the response preamble does not decode; ";
    }
    const std::string& outcome = answer.at("outcome").as_string();
    if (outcome == "ok" && preamble.status != 0) {
        errors += "refused with status " + number_text(preamble.status) + " (detail " +
                  number_text(preamble.detail_code) + "), expected OK; ";
    } else if (outcome == "refused" && preamble.status == 0) {
        errors += "answered OK, expected a refusal; ";
    } else if (outcome != "ok" && outcome != "refused" && outcome != "not_fixed") {
        errors += "an unknown outcome '" + outcome + "'; ";
    }
    if (answer.has("status") && preamble.status != answer.at("status").as_uint64()) {
        errors += "status " + number_text(preamble.status) + ", expected " +
                  number_text(answer.at("status").as_uint64()) + "; ";
    }
    if (answer.has("detail_code") && preamble.detail_code != answer.at("detail_code").as_uint64()) {
        errors += "detail " + number_text(preamble.detail_code) + ", expected " +
                  number_text(answer.at("detail_code").as_uint64()) + "; ";
    }
    // `comparison.detail_code`: an ok answer's detail is 0, stated or not (D-090 part 3).
    if (outcome == "ok" && preamble.detail_code != 0) {
        errors += "an OK answer with detail " + number_text(preamble.detail_code) + "; ";
    }
    // `comparison.fields`: a refusal whose expectation lists no fields carries field 1 only.
    if (outcome == "refused" && !answer.has("fields") && !carries_field_one_only(got.payload)) {
        errors += "a refusal carrying a field other than the preamble; ";
    }
    if (answer.has("fields")) {
        compare_fields(got.header.message_type, answer.at("fields"), got.payload, errors);
    }
    return errors;
}

// `expect`: one answer, or `any_of` two the documents both allow.
std::string compare_expectation(const JsonValue& expect, const JsonValue& step, const Answer& got,
                                const Recorded& recorded) {
    if (!expect.has("any_of")) {
        return compare_answer(expect, step, got, recorded);
    }
    const JsonValue& answers = expect.at("any_of");
    std::string all;
    for (std::size_t index = 0; index < answers.size(); index = index + 1) {
        const std::string errors = compare_answer(answers.at(index), step, got, recorded);
        if (errors.empty()) {
            return "";
        }
        all += "any_of[" + number_text(index) + "]: " + errors;
    }
    return all;
}

// `expect.state_after`, read from the target rather than from what it answered.
std::string compare_state(const JsonValue& state, Target& target) {
    std::string errors;
    if (known_keys(state, {"active_project_revision", "staging", "subscribed"}) != state.size()) {
        errors += "state_after holds a key this runner does not read; ";
    }
    Dispatcher& dispatcher = target.dispatcher();

    const uint64_t revision = state.at("active_project_revision").as_uint64();
    if (target.persisted_revision() != revision) {
        errors += "the configuration slots hold revision " +
                  number_text(target.persisted_revision()) + ", expected " +
                  number_text(revision) + "; ";
    }
    if (dispatcher.device().project_revision != revision) {
        errors += "the dispatcher reports revision " +
                  number_text(dispatcher.device().project_revision) + ", expected " +
                  number_text(revision) + "; ";
    }

    StagedTransaction persisted;
    const bool staged = target.staging().recover_transaction(persisted);
    const JsonValue& staging = state.at("staging");
    if (staging.is_null()) {
        if (dispatcher.staging_active()) {
            errors += "the dispatcher holds a staged transaction, expected none; ";
        }
        if (staged) {
            errors += "the staging flash records a transaction, expected none; ";
        }
    } else {
        const std::string& transaction = staging.at("transaction_id_hex").as_string();
        const uint64_t next_offset = staging.at("next_offset").as_uint64();
        if (!dispatcher.staging_active()) {
            errors += "the dispatcher holds no staged transaction; ";
        } else if (dispatcher.staged_next_offset() != next_offset) {
            errors += "the dispatcher's next offset is " +
                      number_text(dispatcher.staged_next_offset()) + ", expected " +
                      number_text(next_offset) + "; ";
        }
        if (!staged) {
            errors += "the staging flash records no transaction; ";
        } else {
            const std::string recorded = hex_from_bytes(persisted.transaction_id.data(),
                                                        persisted.transaction_id.length());
            if (recorded != transaction) {
                errors += "the staging flash records transaction " + recorded + "; ";
            }
            if (persisted.next_offset != next_offset) {
                errors += "the staging flash records next offset " +
                          number_text(persisted.next_offset) + ", expected " +
                          number_text(next_offset) + "; ";
            }
        }
    }

    if (dispatcher.telemetry_subscribed() != state.at("subscribed").as_boolean()) {
        errors += dispatcher.telemetry_subscribed() ? "subscribed, expected not; "
                                                    : "not subscribed, expected subscribed; ";
    }
    return errors;
}

// --- scenarios ----------------------------------------------------------------------------

bool runs_on_firmware(const JsonValue& scenario) {
    const JsonValue& endpoints = scenario.at("endpoints");
    for (std::size_t index = 0; index < endpoints.size(); index = index + 1) {
        if (endpoints.at(index).as_string() == "firmware") {
            return true;
        }
    }
    return false;
}

struct ScenarioRun {
    std::size_t steps = 0;
    std::vector<std::string> failures;   // "step: what differed", in order
};

// Every step of one scenario, in order, against one fresh target (`how_to_run.scenarios`).
ScenarioRun run_scenario(const JsonValue& scenario, const Fixture& fixture) {
    ScenarioRun run;
    Target target(fixture);
    const std::string setup = target.setup_problem();
    if (!setup.empty()) {
        run.failures.push_back("fixture: " + setup);
        return run;
    }
    Recorded recorded;
    // What the most recent CommitProvision answered, for `reconnect_after_commit`.
    bool reboot_required = false;

    const JsonValue& steps = scenario.at("steps");
    for (std::size_t index = 0; index < steps.size(); index = index + 1) {
        const JsonValue& step = steps.at(index);
        const std::string& op = step.at("op").as_string();
        run.steps = run.steps + 1;

        if (op == "reconnect") {
            target.reconnect();
            continue;
        }
        if (op == "reboot") {
            target.reboot();
            continue;
        }
        if (op == "reconnect_after_commit") {
            if (reboot_required) {
                target.reboot();
            } else {
                target.reconnect();
            }
            continue;
        }

        const std::string& name = step.at("name").as_string();
        if (op == "event") {
            // A device-to-Console event: the firmware's bounded decoder must accept exactly the
            // events the corpus says decode, and the subscription it belongs to is open.
            const std::vector<uint8_t> payload = step.at("payload_hex").as_bytes_from_hex();
            TelemetryEvent event;
            const bool decodes = decode_telemetry_event(payload.data(), payload.size(), event);
            const bool should = step.at("decode").as_string() == "ok";
            if (decodes != should) {
                run.failures.push_back(name + ": the bounded decoder " +
                                       (decodes ? "accepts" : "refuses") + " it");
            }
            if (!target.dispatcher().telemetry_subscribed()) {
                run.failures.push_back(name + ": no subscription is open");
            }
            continue;
        }
        if (op != "request") {
            run.failures.push_back(name + ": an op this runner does not know");
            continue;
        }

        const JsonValue& expect = step.at("expect");
        std::string errors;
        if (known_keys(expect, {"any_of", "state_after", "basis", "response", "same_response_as",
                                "outcome", "status", "status_name", "detail_code", "detail_name",
                                "not_fixed", "fields"}) != expect.size()) {
            errors += "expect holds a key this runner does not read; ";
        }
        const Answer got = send(target.dispatcher(), step);
        errors += compare_expectation(expect, step, got, recorded);
        errors += compare_state(expect.at("state_after"), target);
        if (got.present) {
            recorded[name] = got.record;
        }
        if (step.at("message_type").as_uint64() ==
            static_cast<uint16_t>(MessageType::COMMIT_PROVISION)) {
            CommitProvisionResponse response;
            reboot_required = got.framed &&
                              decode_commit_provision_response(got.payload.data(),
                                                               got.payload.size(), response) &&
                              response.status.status == 0 && response.reboot_required;
        }
        if (!errors.empty()) {
            // Each finding ends "; ". The last one's separator is dropped.
            run.failures.push_back(name + ": " + errors.substr(0, errors.size() - 2));
        }
    }
    return run;
}

// Every firmware scenario of one G2 item. Each failing step is reported by scenario and step
// name, and the scenario goes on, so one defect shows every step it reaches.
void run_item(uint64_t item) {
    const Fixture fixture = read_fixture(corpus());
    const JsonValue& scenarios = corpus().at("scenarios");
    std::size_t scenario_count = 0;
    std::size_t step_count = 0;
    for (std::size_t index = 0; index < scenarios.size(); index = index + 1) {
        const JsonValue& scenario = scenarios.at(index);
        if (scenario.at("item").as_uint64() != item || !runs_on_firmware(scenario)) {
            continue;
        }
        const std::string& name = scenario.at("name").as_string();
        const ScenarioRun run = run_scenario(scenario, fixture);
        scenario_count = scenario_count + 1;
        step_count = step_count + run.steps;
        for (const std::string& failure : run.failures) {
            obduck::test::report_failure(__FILE__, __LINE__, name + "/" + failure);
        }
    }
    std::printf("        item %llu: %zu scenarios, %zu steps\n",
                static_cast<unsigned long long>(item), scenario_count, step_count);
    OBDUCK_CHECK(scenario_count > 0);
}

}  // namespace

OBDUCK_TEST(item_4_hello_negotiation_get_status_and_duplicate_requests) {
    run_item(4);
}

OBDUCK_TEST(item_5_the_provisioning_transaction_and_its_failures) {
    run_item(5);
}

OBDUCK_TEST(item_6_subscribe_unsubscribe_and_bounded_telemetry_events) {
    run_item(6);
}

// The three tests above select by item. A firmware scenario under any other item would run
// nowhere, and a skipped scenario looks exactly like a passing one.
OBDUCK_TEST(every_firmware_scenario_is_under_an_item_run_here) {
    const JsonValue& scenarios = corpus().at("scenarios");
    std::size_t firmware = 0;
    for (std::size_t index = 0; index < scenarios.size(); index = index + 1) {
        const JsonValue& scenario = scenarios.at(index);
        if (!runs_on_firmware(scenario)) {
            continue;
        }
        const uint64_t item = scenario.at("item").as_uint64();
        OBDUCK_CHECK(item >= 4 && item <= 6);
        firmware = firmware + 1;
    }
    OBDUCK_CHECK(firmware > 0);
}
