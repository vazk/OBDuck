// schema/testvectors/usb_object_exchanges_v1.json on the firmware endpoint, through the REAL
// display-bundle activator (D-094; docs/17 § Required vectors, step 7b item 2).
//
// object_store's usb_object_exchange_vector_test runs this corpus with a fake activator, to pin
// the dispatcher. This runner pins the Gauge: every scenario runs against a Gauge built as
// product_stack builds one - product_stack::GaugeDisplay over two display slots and the object
// staging slot on simulated NOR flash, display_bundle's DisplayBundleActivator and
// DisplayBundleStatus judging the corpus's bundles by decoding them, the corpus's own fixture
// dictionary parsed as the provisioned one, real SHA-256 through provisioning's
// BufferedSha256Digest sized as product_stack sizes it, the real dispatcher, and IdentifyGauge
// through GaugeDisplay. A reboot rebuilds all of it from the same flash and runs the boot
// selection again, as a power cycle does. A reconnect is connection_reset(). A Hub and a Bridge
// are built as MVP builds them: with no object service. No verdict table: a bundle is accepted or
// refused by the code a Gauge runs.
//
// How a step is read is the corpus's `how_to_run` and `comparison`, exactly as in object_store's
// runner, whose comparison this copies: a request goes through a RecordReceiver byte by byte; its
// answer must carry the response header, then the status and detail always; an OK answer's
// listed fields exactly, and its whole payload byte for byte against `response.hex`; a refusal's
// payload the preamble alone, with `human_detail_starts_with` where given. `state_after` is read
// from the target itself: the active and previous slots from what a reboot would select over the
// persisted slots, through the real boot selection, and staging from both the dispatcher and what
// the staging flash records.
//
// KNOWN DIVERGENCES. Where the corpus and the real Gauge disagree, the step is named in
// KNOWN_DIVERGENCES with what the Gauge answers instead. Such a step must still fail, and fail in
// exactly that way: a divergence that changes, or stops, fails the run, so the table cannot
// outlive the disagreement it records. Every other step must pass.

#include "obduck/object_store/flash_object_staging_store.hpp"
#include "obduck/product_stack/gauge_display.hpp"
#include "obduck/provisioning/buffered_digest.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/usb_protocol/object_messages.hpp"
#include "obduck/usb_protocol/object_service.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "display_bundle_test_support.hpp"
#include "obduck_test.hpp"
#include "object_store_test_support.hpp"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ds = obduck::display_bundle::test_support;
namespace os = obduck::object_store::test_support;

using namespace obduck::usb_protocol;
using obduck::display_bundle::DisplayBundleStatus;
using obduck::display_bundle::DisplayBundleStore;
using obduck::display_bundle::DisplayBundleWorkspace;
using obduck::display_bundle::DisplaySlotStore;
using obduck::display_bundle::DisplayTarget;
using obduck::display_bundle::SlotInfo;
using obduck::object_store::FlashObjectStagingStore;
using obduck::object_store::OBJECT_STAGING_METADATA_SECTORS;
using obduck::product_stack::DISPLAY_DIGEST_BYTES;
using obduck::product_stack::GaugeDisplay;
using obduck::product_stack::GaugeDisplayMemory;
using obduck::vectors::JsonValue;
using obduck::vectors::hex_from_bytes;

namespace {

const char* const CORPUS = "usb_object_exchanges_v1.json";

const JsonValue& corpus() {
    static const JsonValue document = obduck::vectors::load_vector(CORPUS);
    return document;
}

std::string number_text(uint64_t value) {
    return std::to_string(static_cast<unsigned long long>(value));
}

std::string sha_hex(const std::vector<uint8_t>& bytes) {
    const Sha256 sha = os::sha256_of(bytes);
    return hex_from_bytes(sha.data(), sha.length());
}

std::string digest_hex(const obduck::crypto::Sha256Digest& digest) {
    return hex_from_bytes(digest.data(), digest.size());
}

// How many of `keys` the object holds. Equal to its size when it holds no other key: a key
// this runner does not read is a failure, because skipped, it would look exactly like a pass.
std::size_t known_keys(const JsonValue& object, std::initializer_list<const char*> keys) {
    std::size_t found = 0;
    for (const char* key : keys) {
        if (object.has(key)) {
            found = found + 1;
        }
    }
    return found;
}

// --- known divergences ------------------------------------------------------------------------

// A step where the corpus and the real Gauge disagree, with every fragment the step's failure
// must contain. Recorded for the owner, never silently passed.
struct Divergence {
    const char* scenario;
    const char* step;
    const char* fragments[3];
    const char* why;
};

// docs/17 § Object transfer and layout install: the display slots left after the provisioning
// partitions are erased "target a stable ID the Gauge no longer has, so they are ignored", and
// its boot table's "Nothing stored for this device" row is NONE. display_bundle follows that: a
// slot naming another stable ID counts as nothing stored, and never makes a boot FELL_BACK or
// REFUSED (display_store.hpp). The corpus instead puts FOREIGN, a bundle for another Gauge, in
// the newest slot to produce FELL_BACK and REFUSED with boot_detail DEVICE_MISMATCH.
const Divergence KNOWN_DIVERGENCES[] = {
    {"boot_fallback",
     "status_fell_back",
     {"fields.boot_outcome is 2, expected 3", "fields.boot_detail is '', expected 'DEVICE_MISMATCH'",
      nullptr},
     "a foreign newest slot: the Gauge answers ACTIVE from the other slot, the corpus FELL_BACK"},
    {"boot_refused",
     "status",
     {"fields.boot_outcome is 1, expected 4", nullptr, nullptr},
     "a foreign only slot: the Gauge answers NONE with DEVICE_MISMATCH, the corpus REFUSED"},
};

const Divergence* divergence_for(const std::string& scenario, const std::string& step) {
    for (const Divergence& divergence : KNOWN_DIVERGENCES) {
        if (scenario == divergence.scenario && step == divergence.step) {
            return &divergence;
        }
    }
    return nullptr;
}

// --- the fixture ----------------------------------------------------------------------------

struct Fixture {
    std::vector<uint8_t> device_id;
    std::string hardware;
    std::string dictionary;   // the canonical text, the provisioned dictionary
    uint32_t panel = 0;
    uint32_t provisioning_state = 0;
    uint32_t max_chunk_bytes = 0;
    std::map<std::string, std::vector<uint8_t>> bundles;   // name -> bytes
};

Fixture read_fixture(std::string& problem) {
    const JsonValue& device = corpus().at("fixture").at("device");
    Fixture out;
    out.device_id = device.at("device_id_hex").as_bytes_from_hex();
    out.hardware = device.at("hardware").as_string();
    out.panel = static_cast<uint32_t>(device.at("panel").as_uint64());
    out.provisioning_state = static_cast<uint32_t>(device.at("provisioning_state").as_uint64());
    out.max_chunk_bytes = static_cast<uint32_t>(device.at("max_chunk_bytes").as_uint64());
    if (static_cast<uint32_t>(device.at("kind").as_uint64()) != DEVICE_ROLE_GAUGE) {
        problem += "the fixture device is not a Gauge; ";
    }
    // What GetObjectStatus advertises comes from the Gauge's code, and the answers are compared
    // byte for byte; these say only that the fixture describes this build.
    if (device.at("max_encoded_bytes").as_uint64() != MAX_DISPLAY_BUNDLE_BYTES) {
        problem += "the fixture's max_encoded_bytes is not this build's; ";
    }
    const JsonValue& formats = device.at("supported_formats");
    if (formats.size() != 1 || formats.at(0).as_uint64() != SUPPORTED_DISPLAY_BUNDLE_FORMAT) {
        problem += "the fixture's supported_formats are not this build's; ";
    }

    // The provisioned dictionary: the text the corpus carries, which must hash to the identity
    // the fixture device reports and parse as the Gauge parses it.
    const JsonValue& dictionary = corpus().at("fixture").at("dictionary");
    out.dictionary = dictionary.at("canonical_text").as_string();
    obduck::gauge_ui::SignalDictionary parsed;
    if (parsed.parse(reinterpret_cast<const uint8_t*>(out.dictionary.data()),
                     out.dictionary.size()) != obduck::gauge_ui::ParseStatus::OK) {
        problem += "the fixture dictionary does not parse; ";
    } else if (digest_hex(parsed.identity()) != dictionary.at("sha256_hex").as_string() ||
               digest_hex(parsed.identity()) != device.at("dictionary_sha256_hex").as_string()) {
        problem += "the fixture dictionary is not the device's dictionary_sha256; ";
    }

    // Every bundle hashes to its stated SHA-256. The reader has no key iteration, so the names
    // are listed, and a bundle the list misses fails the count.
    const JsonValue& bundles = corpus().at("bundles");
    std::size_t named = 0;
    for (const char* name : {"X", "Y", "BAD", "OTHER_DICTIONARY", "OTHER_PANEL", "FOREIGN"}) {
        if (!bundles.has(name)) {
            problem += std::string("the corpus carries no bundle ") + name + "; ";
            continue;
        }
        named = named + 1;
        const JsonValue& bundle = bundles.at(name);
        const std::vector<uint8_t> bytes = bundle.at("hex").as_bytes_from_hex();
        if (sha_hex(bytes) != bundle.at("sha256_hex").as_string() ||
            bytes.size() != bundle.at("encoded_size").as_uint64()) {
            problem += std::string("bundle ") + name + " is not its stated SHA-256 and size; ";
        }
        out.bundles[name] = bytes;
    }
    if (named != bundles.size()) {
        problem += "the corpus carries a bundle this runner does not list; ";
    }
    return out;
}

// --- the target ------------------------------------------------------------------------------

// The display slots, with one write the runner can make fail ("fail_next_store_write": "the
// next write to a display slot fails").
class FailingSlots : public obduck::provisioning::SlotStorage {
public:
    explicit FailingSlots(ds::SimSlots& slots) : slots_(slots) {}

    std::size_t slot_bytes() const override {
        return slots_.slot_bytes();
    }
    bool erase(uint8_t slot) override {
        return slots_.erase(slot);
    }
    bool write(uint8_t slot, std::size_t offset, const uint8_t* data, std::size_t length) override {
        if (fail_next_write) {
            fail_next_write = false;
            return false;
        }
        return slots_.write(slot, offset, data, length);
    }
    bool read(uint8_t slot, std::size_t offset, uint8_t* out, std::size_t length) const override {
        return slots_.read(slot, offset, out, length);
    }

    bool fail_next_write = false;

private:
    ds::SimSlots& slots_;
};

struct Device {
    uint32_t kind = DEVICE_ROLE_GAUGE;
    uint32_t provisioning_state = PROVISIONING_STATE_PROVISIONED;
    uint32_t panel = 0;
    uint32_t max_chunk_bytes = 0;

    bool provisioned() const {
        return provisioning_state == PROVISIONING_STATE_PROVISIONED;
    }
};

uint32_t g_now_ms = 0;

uint32_t clock_ms() {
    return g_now_ms;
}

// What survives a power cycle: the two display slots and the staging flash.
struct Flash {
    ds::PowerBudget slot_power;
    ds::SimSlots slots{slot_power};
    FailingSlots failing{slots};
    os::PowerBudget staging_power;
    os::SimFlash staging{os::staging_flash_bytes(MAX_DISPLAY_BUNDLE_BYTES), staging_power};
};

// One boot: what product_stack::start() builds from flash at power-on.
class Boot {
public:
    Boot(const Fixture& fixture, const Device& device, Flash& flash)
        : workspace_(new DisplayBundleWorkspace()),
          dictionary_(new obduck::gauge_ui::SignalDictionary()),
          layout_(new obduck::gauge_ui::DisplayLayout()),
          digest_buffer_(DISPLAY_DIGEST_BYTES, 0),
          digest_(digest_buffer_.data(), digest_buffer_.size()) {
        GaugeDisplayMemory memory;
        memory.workspace = workspace_.get();
        memory.dictionary = dictionary_.get();
        memory.layout = layout_.get();
        display_.reset(new GaugeDisplay(flash.failing, flash.staging, memory, &clock_ms));
        // product_stack hands the display a configuration only when it validated: never in
        // FACTORY, and never in FAULTED, whose identities remain but whose dictionary failed.
        const bool configured = device.provisioned();
        display_->boot(configured ? fixture.device_id.data() : nullptr, fixture.hardware.c_str(),
                       configured ? reinterpret_cast<const uint8_t*>(fixture.dictionary.data())
                                  : nullptr,
                       configured ? fixture.dictionary.size() : 0);
        // app_main, once the panel identified. Panel 0 is a display that did not start.
        if (device.panel != DISPLAY_PROFILE_UNSPECIFIED) {
            display_->set_display_profile(device.panel);
        }

        DeviceState state;
        state.kind = device.kind;
        state.hardware_revision.assign(fixture.hardware.c_str());
        state.firmware_version.assign("display-bundle-exchange-test");
        if (device.provisioning_state != PROVISIONING_STATE_FACTORY) {
            state.device_id.assign(fixture.device_id.data(), fixture.device_id.size());
            const uint8_t project[16] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
                                         0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF};
            state.project_id.assign(project, sizeof(project));
            state.project_revision = 1;
            const std::vector<uint8_t> identity = obduck::vectors::require_bytes_from_hex(
                corpus().at("fixture").at("device").at("dictionary_sha256_hex").as_string());
            state.dictionary_sha256.assign(identity.data(), identity.size());
        }
        state.configuration_fault = device.provisioning_state == PROVISIONING_STATE_FAULTED;

        DispatcherConfig config;
        config.origin = TransportOrigin::LOCAL_USB;
        config.device = state;
        config.digest = &digest_;
        // MVP: only a Gauge serves the family; a Hub and a Bridge are built without it.
        if (device.kind == DEVICE_ROLE_GAUGE) {
            config.objects = display_->service();
            config.max_object_chunk_bytes = device.max_chunk_bytes;
        }
        dispatcher_.reset(new Dispatcher(config));
    }

    Dispatcher& dispatcher() {
        return *dispatcher_;
    }

    const FlashObjectStagingStore& staging() const {
        return display_->staging();
    }

private:
    std::unique_ptr<DisplayBundleWorkspace> workspace_;
    std::unique_ptr<obduck::gauge_ui::SignalDictionary> dictionary_;
    std::unique_ptr<obduck::gauge_ui::DisplayLayout> layout_;
    std::vector<uint8_t> digest_buffer_;
    obduck::provisioning::BufferedSha256Digest digest_;
    std::unique_ptr<GaugeDisplay> display_;
    std::unique_ptr<Dispatcher> dispatcher_;
};

// What a reboot would select from the persisted slots, read through the real boot selection on
// a probe of its own, so reading it changes nothing about the running boot.
struct Selection {
    std::string active;
    std::string previous;
};

class Target {
public:
    Target(const Fixture& fixture, const Device& device)
        : fixture_(fixture), device_(device), probe_(new DisplayBundleWorkspace()),
          probe_layout_(new obduck::gauge_ui::DisplayLayout()) {
        probe_dictionary_.parse(reinterpret_cast<const uint8_t*>(fixture.dictionary.data()),
                                fixture.dictionary.size());
        boot_.reset(new Boot(fixture_, device_, flash_));
    }

    void reconnect() {
        dispatcher().connection_reset();
    }

    void reboot() {
        boot_.reset();
        boot_.reset(new Boot(fixture_, device_, flash_));
    }

    Dispatcher& dispatcher() {
        return boot_->dispatcher();
    }

    const FlashObjectStagingStore& staging() const {
        return boot_->staging();
    }

    Flash& flash() {
        return flash_;
    }

    Selection persisted() {
        Selection selection;
        DisplayTarget target;
        target.set_configuration(device_.provisioned() ? fixture_.device_id.data() : nullptr,
                                 fixture_.hardware.c_str(),
                                 device_.provisioned() ? &probe_dictionary_ : nullptr);
        DisplayBundleStore store(flash_.slots, *probe_);
        store.select_at_boot(target, *probe_layout_);
        const uint8_t active = store.in_use_slot();
        if (active == obduck::display_bundle::DISPLAY_SLOT_NONE) {
            return selection;
        }
        selection.active = digest_hex(store.record(active).info.object_sha256);
        // docs/17: previous is the other slot when it is acceptable for this device.
        const uint8_t other = active == 0 ? 1 : 0;
        if (store.record(other).info.valid && store.record(other).accepted) {
            selection.previous = digest_hex(store.record(other).info.object_sha256);
        }
        return selection;
    }

    // "replace_slot": the newest slot's payload becomes `bytes`, its digest recomputed, its
    // sequence kept, so the slot is intact and still the newest.
    bool replace_newest(const std::vector<uint8_t>& bytes) {
        DisplaySlotStore raw(flash_.slots, probe_->slot_work, sizeof(probe_->slot_work));
        const SlotInfo first = raw.inspect(0);
        const SlotInfo second = raw.inspect(1);
        if (!first.valid && !second.valid) {
            return false;
        }
        const uint8_t newest = (second.valid && (!first.valid || second.sequence > first.sequence))
                                   ? 1
                                   : 0;
        const SlotInfo& info = newest == 0 ? first : second;
        return raw.write(newest, bytes.data(), bytes.size(), info.sequence, info.object_format) ==
               obduck::provisioning::StoreError::OK;
    }

private:
    const Fixture& fixture_;
    Device device_;
    Flash flash_;
    std::unique_ptr<DisplayBundleWorkspace> probe_;
    std::unique_ptr<obduck::gauge_ui::DisplayLayout> probe_layout_;
    obduck::gauge_ui::SignalDictionary probe_dictionary_;
    std::unique_ptr<Boot> boot_;
};

// --- one exchange -------------------------------------------------------------------------

struct Answer {
    bool present = false;
    bool framed = false;
    UsbHeader header;
    std::vector<uint8_t> payload;
};

Answer send(Dispatcher& dispatcher, uint16_t message_type, uint32_t request_id,
            const std::vector<uint8_t>& payload) {
    UsbHeader header;
    header.major = 1;
    header.minor = 0;
    header.message_type = message_type;
    header.flags = FLAG_REQUEST;
    header.request_id = request_id;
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
    RecordReceiver reply_receiver;
    std::size_t records = 0;
    for (std::size_t index = 0; index < reply.record_length; index = index + 1) {
        const ReceiveOutcome outcome = reply_receiver.push(reply.record[index]);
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

// The fixture's Hello: console_protocol_major 1, minor 0, version "0.1.0".
bool say_hello(Dispatcher& dispatcher, std::string& problem) {
    const std::string text = corpus().at("fixture").at("hello").at("protoc_text").as_string();
    if (text != "console_protocol_major: 1\nconsole_protocol_minor: 0\nconsole_version: \"0.1.0\"\n") {
        problem += "the fixture's Hello is not the one this runner sends; ";
    }
    HelloRequest hello;
    hello.console_protocol_major = 1;
    hello.console_protocol_minor = 0;
    hello.console_version.assign("0.1.0");
    uint8_t buffer[MAX_HELLO_REQUEST_ENCODED] = {};
    std::size_t length = 0;
    encode_hello_request(hello, buffer, sizeof(buffer), length);
    const Answer answer = send(dispatcher, static_cast<uint16_t>(MessageType::HELLO), 1,
                               std::vector<uint8_t>(buffer, buffer + length));
    ResponseStatus preamble;
    return answer.framed &&
           decode_response_preamble(answer.payload.data(), answer.payload.size(), preamble) &&
           preamble.status == 0;
}

// --- comparison ---------------------------------------------------------------------------

// The fields an expectation lists, each compared exactly. A listed field this runner does not
// compare is itself a failure.
class FieldCheck {
public:
    FieldCheck(const JsonValue& expected, const std::string& path, std::string& errors)
        : expected_(expected), path_(path), errors_(errors) {}

    void number(const char* name, uint64_t actual) {
        if (take(name) && actual != expected_.at(name).as_uint64()) {
            fail(name, number_text(actual) + ", expected " +
                           number_text(expected_.at(name).as_uint64()));
        }
    }

    void flag(const char* name, bool actual) {
        if (take(name) && actual != expected_.at(name).as_boolean()) {
            fail(name, actual ? "true, expected false" : "false, expected true");
        }
    }

    template <std::size_t CAPACITY>
    void bytes(const char* name, const pb::BoundedBytes<CAPACITY>& actual) {
        if (!take(name)) {
            return;
        }
        const std::string got = hex_from_bytes(actual.data(), actual.length());
        if (got != expected_.at(name).as_string()) {
            fail(name, "'" + got + "', expected '" + expected_.at(name).as_string() + "'");
        }
    }

    template <std::size_t CAPACITY>
    void text(const char* name, const pb::BoundedString<CAPACITY>& actual) {
        if (!take(name)) {
            return;
        }
        const std::string got(actual.data(), actual.length());
        if (got != expected_.at(name).as_string()) {
            fail(name, "'" + got + "', expected '" + expected_.at(name).as_string() + "'");
        }
    }

    void numbers(const char* name, const uint32_t* actual, std::size_t count) {
        if (!take(name)) {
            return;
        }
        const JsonValue& want = expected_.at(name);
        bool same = want.size() == count;
        for (std::size_t index = 0; same && index < count; index = index + 1) {
            same = want.at(index).as_uint64() == actual[index];
        }
        if (!same) {
            fail(name, "a different list");
        }
    }

    // A StoredObject: null means absent.
    void stored(const char* name, const StoredObjectStatus& actual) {
        if (!take(name)) {
            return;
        }
        const JsonValue& want = expected_.at(name);
        if (want.is_null()) {
            if (actual.present) {
                fail(name, "present, expected absent");
            }
            return;
        }
        if (!actual.present) {
            fail(name, "absent, expected present");
            return;
        }
        FieldCheck nested(want, path_ + "." + name, errors_);
        nested.bytes("sha256_hex", actual.sha256);
        nested.number("encoded_size", actual.encoded_size);
        nested.number("format_version", actual.format_version);
        nested.finish();
    }

    void display(const char* name, const GetObjectStatusResponse& actual) {
        if (!take(name)) {
            return;
        }
        const JsonValue& want = expected_.at(name);
        if (want.is_null()) {
            if (actual.has_display) {
                fail(name, "present, expected absent");
            }
            return;
        }
        if (!actual.has_display) {
            fail(name, "absent, expected present");
            return;
        }
        FieldCheck nested(want, path_ + "." + name, errors_);
        nested.number("display_profile", actual.display_profile);
        nested.flag("dictionary_current", actual.dictionary_current);
        nested.flag("built_in_layout", actual.built_in_layout);
        nested.finish();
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

void compare_fields(uint16_t message_type, const JsonValue& expected,
                    const std::vector<uint8_t>& payload, std::string& errors) {
    const uint8_t* data = payload.data();
    const std::size_t length = payload.size();
    FieldCheck check(expected, "fields", errors);
    bool decoded = false;
    switch (static_cast<MessageType>(message_type)) {
        case MessageType::BEGIN_OBJECT_TRANSFER: {
            BeginObjectTransferResponse message;
            decoded = decode_begin_object_transfer_response(data, length, message);
            check.bytes("transaction_id_hex", message.transaction_id);
            check.number("next_offset", message.next_offset);
            check.number("max_chunk_bytes", message.max_chunk_bytes);
            check.flag("resumed", message.resumed);
            break;
        }
        case MessageType::WRITE_OBJECT_CHUNK: {
            WriteObjectChunkResponse message;
            decoded = decode_write_object_chunk_response(data, length, message);
            check.number("next_offset", message.next_offset);
            check.flag("duplicate_accepted", message.duplicate_accepted);
            break;
        }
        case MessageType::GET_OBJECT_TRANSFER_STATUS: {
            GetObjectTransferStatusResponse message;
            decoded = decode_get_object_transfer_status_response(data, length, message);
            check.flag("transaction_active", message.transaction_active);
            check.bytes("transaction_id_hex", message.transaction_id);
            check.number("object_type", message.object_type);
            check.bytes("manifest_sha256_hex", message.manifest_sha256);
            check.number("next_offset", message.next_offset);
            check.number("declared_size", message.declared_size);
            break;
        }
        case MessageType::COMMIT_OBJECT_TRANSFER: {
            CommitObjectTransferResponse message;
            decoded = decode_commit_object_transfer_response(data, length, message);
            check.number("object_type", message.object_type);
            check.bytes("active_sha256_hex", message.active_sha256);
            check.flag("reboot_required", message.reboot_required);
            check.flag("already_active", message.already_active);
            break;
        }
        case MessageType::ABORT_OBJECT_TRANSFER: {
            AbortObjectTransferResponse message;
            decoded = decode_abort_object_transfer_response(data, length, message);
            check.flag("staging_cleared", message.staging_cleared);
            break;
        }
        case MessageType::GET_OBJECT_STATUS: {
            GetObjectStatusResponse message;
            decoded = decode_get_object_status_response(data, length, message);
            check.number("object_type", message.object_type);
            check.numbers("supported_formats", message.supported_formats,
                          message.supported_format_count);
            check.number("max_encoded_bytes", message.max_encoded_bytes);
            check.stored("active", message.active);
            check.stored("previous", message.previous);
            check.number("boot_outcome", message.boot_outcome);
            check.text("boot_detail", message.boot_detail);
            check.display("display", message);
            check.bytes("pending_transaction_id_hex", message.pending_transaction_id);
            break;
        }
        case MessageType::IDENTIFY_GAUGE: {
            IdentifyGaugeResponse message;
            decoded = decode_identify_gauge_response(data, length, message);
            check.number("duration_ms", message.duration_ms);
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

std::string compare_answer(const JsonValue& step, const Answer& got) {
    const JsonValue& expect = step.at("expect");
    if (!got.present) {
        return "no response; ";
    }
    if (!got.framed) {
        return "the response is not exactly one valid record; ";
    }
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

    ResponseStatus preamble;
    if (!decode_response_preamble(got.payload.data(), got.payload.size(), preamble)) {
        return errors + "the response preamble does not decode; ";
    }
    const uint64_t status = expect.at("status").as_uint64();
    const uint64_t detail = expect.at("detail_code").as_uint64();
    if (preamble.status != status || preamble.detail_code != detail) {
        errors += "answered " + number_text(preamble.status) + "/" +
                  number_text(preamble.detail_code) + ", expected " + number_text(status) + " " +
                  expect.at("status_name").as_string() + "/" + number_text(detail) + " " +
                  expect.at("detail_name").as_string() + "; ";
    }
    const std::string human(preamble.human_detail.data(), preamble.human_detail.length());
    if (expect.has("human_detail_starts_with")) {
        const std::string& prefix = expect.at("human_detail_starts_with").as_string();
        if (human.compare(0, prefix.size(), prefix) != 0) {
            errors += "human_detail '" + human + "' does not begin with " + prefix + "; ";
        }
    }

    if (status == 0) {
        compare_fields(got.header.message_type, expect.at("fields"), got.payload, errors);
        // protoc's encoding of the whole answer: no field the expectation leaves out.
        const std::string want = step.at("response").at("hex").as_string();
        const std::string have = hex_from_bytes(got.payload);
        if (have != want) {
            errors += "the payload is " + have + ", protoc's is " + want + "; ";
        }
    } else {
        // "A refusal is the preamble alone."
        uint8_t alone[160] = {};
        std::size_t alone_length = 0;
        if (!encode_status_only_payload(preamble, alone, sizeof(alone), alone_length) ||
            std::vector<uint8_t>(alone, alone + alone_length) != got.payload) {
            errors += "the refusal carries more than its preamble; ";
        }
        if (expect.has("fields") && expect.at("fields").size() != 0) {
            errors += "a refusal lists fields; ";
        }
    }
    return errors;
}

// `state_after`, read from the target rather than from what it answered.
std::string compare_state(const JsonValue& state, Target& target) {
    std::string errors;
    if (known_keys(state, {"active_sha256_hex", "previous_sha256_hex", "staged"}) != state.size()) {
        errors += "state_after holds a key this runner does not read; ";
    }
    const Selection persisted = target.persisted();
    const std::string& active = persisted.active;
    const std::string& previous = persisted.previous;
    if (active != state.at("active_sha256_hex").as_string()) {
        errors += "the active slot holds '" + active + "', expected '" +
                  state.at("active_sha256_hex").as_string() + "'; ";
    }
    if (previous != state.at("previous_sha256_hex").as_string()) {
        errors += "the previous slot holds '" + previous + "', expected '" +
                  state.at("previous_sha256_hex").as_string() + "'; ";
    }

    Dispatcher& dispatcher = target.dispatcher();
    StagedObjectTransaction persisted_staging;
    const bool staged = target.staging().recover_transaction(persisted_staging);
    const JsonValue& expected = state.at("staged");
    if (expected.is_null()) {
        if (dispatcher.object_staging_active()) {
            errors += "the dispatcher holds a staged object, expected none; ";
        }
        if (staged) {
            errors += "the staging flash records a transaction, expected none; ";
        }
        return errors;
    }
    const std::string& id = expected.at("transaction_id_hex").as_string();
    const uint64_t next_offset = expected.at("next_offset").as_uint64();
    if (!dispatcher.object_staging_active()) {
        errors += "the dispatcher holds no staged object; ";
    } else {
        const TransactionId& held = dispatcher.object_staged_transaction_id();
        if (hex_from_bytes(held.data(), held.length()) != id) {
            errors += "the dispatcher holds another transaction; ";
        }
        if (dispatcher.object_staged_next_offset() != next_offset) {
            errors += "the dispatcher's next offset is " +
                      number_text(dispatcher.object_staged_next_offset()) + ", expected " +
                      number_text(next_offset) + "; ";
        }
    }
    if (!staged) {
        errors += "the staging flash records no transaction; ";
    } else {
        const std::string recorded = hex_from_bytes(persisted_staging.transaction_id.data(),
                                                    persisted_staging.transaction_id.length());
        if (recorded != id) {
            errors += "the staging flash records transaction " + recorded + "; ";
        }
        if (persisted_staging.next_offset != next_offset) {
            errors += "the staging flash records next offset " +
                      number_text(persisted_staging.next_offset) + ", expected " +
                      number_text(next_offset) + "; ";
        }
    }
    return errors;
}

// --- scenarios ----------------------------------------------------------------------------

Device device_for(const Fixture& fixture, const JsonValue& overrides, std::string& problem) {
    Device device;
    device.provisioning_state = fixture.provisioning_state;
    device.panel = fixture.panel;
    device.max_chunk_bytes = fixture.max_chunk_bytes;
    if (known_keys(overrides, {"kind", "provisioning_state", "panel", "max_chunk_bytes"}) !=
        overrides.size()) {
        problem += "the scenario overrides a device property this runner does not set; ";
    }
    if (overrides.has("kind")) {
        device.kind = static_cast<uint32_t>(overrides.at("kind").as_uint64());
    }
    if (overrides.has("provisioning_state")) {
        device.provisioning_state =
            static_cast<uint32_t>(overrides.at("provisioning_state").as_uint64());
    }
    if (overrides.has("panel")) {
        device.panel = static_cast<uint32_t>(overrides.at("panel").as_uint64());
    }
    if (overrides.has("max_chunk_bytes")) {
        device.max_chunk_bytes = static_cast<uint32_t>(overrides.at("max_chunk_bytes").as_uint64());
    }
    return device;
}

struct ScenarioRun {
    std::size_t steps = 0;
    std::size_t requests = 0;
    std::vector<std::string> failures;
    // KNOWN_DIVERGENCES entries this scenario met exactly as recorded.
    std::vector<const Divergence*> divergences;
};

std::string trimmed(const std::string& errors) {
    return errors.size() >= 2 ? errors.substr(0, errors.size() - 2) : errors;
}

// A request step's verdict. A step named in KNOWN_DIVERGENCES must fail with every recorded
// fragment; any other step must pass.
void judge_step(const std::string& scenario, const std::string& step, const std::string& errors,
                ScenarioRun& run) {
    const Divergence* divergence = divergence_for(scenario, step);
    if (divergence == nullptr) {
        if (!errors.empty()) {
            run.failures.push_back(step + ": " + trimmed(errors));
        }
        return;
    }
    if (errors.empty()) {
        run.failures.push_back(step + ": the recorded divergence no longer happens (" +
                               divergence->why + "); remove it from KNOWN_DIVERGENCES");
        return;
    }
    for (const char* fragment : divergence->fragments) {
        if (fragment != nullptr && errors.find(fragment) == std::string::npos) {
            run.failures.push_back(step + ": diverges otherwise than recorded: " +
                                   trimmed(errors));
            return;
        }
    }
    run.divergences.push_back(divergence);
}

ScenarioRun run_scenario(const JsonValue& scenario, const Fixture& fixture) {
    ScenarioRun run;
    std::string problem;
    const Device device = device_for(fixture, scenario.at("device"), problem);
    if (!problem.empty()) {
        run.failures.push_back("device: " + trimmed(problem));
        return run;
    }
    Target target(fixture, device);

    const JsonValue& steps = scenario.at("steps");
    for (std::size_t index = 0; index < steps.size(); index = index + 1) {
        const JsonValue& step = steps.at(index);
        const std::string& op = step.at("op").as_string();
        run.steps = run.steps + 1;
        const std::string label = "step " + number_text(index) + " (" + op + ")";
        std::string errors;

        if (op == "request") {
            if (known_keys(step, {"op", "name", "message_type", "type_name", "request_id",
                                  "request", "expect", "response"}) != step.size() ||
                known_keys(step.at("expect"),
                           {"status", "status_name", "detail_code", "detail_name", "fields",
                            "state_after", "human_detail_starts_with"}) !=
                    step.at("expect").size() ||
                known_keys(step.at("request"),
                           {"message", "protoc_text", "payload_hex", "payload_note"}) !=
                    step.at("request").size()) {
                errors += "the step holds a key this runner does not read; ";
            }
            run.requests = run.requests + 1;
            const Answer got =
                send(target.dispatcher(), static_cast<uint16_t>(step.at("message_type").as_uint64()),
                     static_cast<uint32_t>(step.at("request_id").as_uint64()),
                     step.at("request").at("payload_hex").as_bytes_from_hex());
            errors += compare_answer(step, got);
            errors += compare_state(step.at("expect").at("state_after"), target);
            judge_step(scenario.at("name").as_string(), step.at("name").as_string(), errors, run);
            continue;
        }

        if (known_keys(step, {"op", "state_after", "note", "offset", "which", "bundle"}) !=
            step.size()) {
            errors += "the op holds a key this runner does not read; ";
        }
        if (op == "hello") {
            if (!say_hello(target.dispatcher(), errors)) {
                errors += "Hello was not answered OK; ";
            }
        } else if (op == "reconnect") {
            target.reconnect();
        } else if (op == "reboot") {
            target.reboot();
        } else if (op == "corrupt_staged_byte") {
            const std::size_t offset = static_cast<std::size_t>(step.at("offset").as_uint64());
            target.flash().staging.invert_byte(OBJECT_STAGING_METADATA_SECTORS * os::FLASH_SECTOR +
                                               offset);
        } else if (op == "fail_next_store_write") {
            target.flash().failing.fail_next_write = true;
        } else if (op == "replace_slot") {
            const auto bundle = fixture.bundles.find(step.at("bundle").as_string());
            if (step.at("which").as_string() != "newest" || bundle == fixture.bundles.end() ||
                !target.replace_newest(bundle->second)) {
                errors += "a slot replacement this runner cannot make; ";
            }
        } else {
            errors += "an op this runner does not know; ";
        }
        if (step.has("state_after")) {
            errors += compare_state(step.at("state_after"), target);
        }
        if (!errors.empty()) {
            run.failures.push_back(label + ": " + trimmed(errors));
        }
    }
    return run;
}

// Every scenario of one corpus item. Each failing step is reported by scenario and step, and
// the scenario goes on, so one defect shows every step it reaches.
void run_item(uint64_t item) {
    std::string problem;
    const Fixture fixture = read_fixture(problem);
    if (!problem.empty()) {
        obduck::test::report_failure(__FILE__, __LINE__, "fixture: " + trimmed(problem));
        return;
    }
    const JsonValue& scenarios = corpus().at("scenarios");
    std::size_t scenario_count = 0;
    std::size_t request_count = 0;
    std::size_t divergence_count = 0;
    for (std::size_t index = 0; index < scenarios.size(); index = index + 1) {
        const JsonValue& scenario = scenarios.at(index);
        if (scenario.at("item").as_uint64() != item) {
            continue;
        }
        const std::string& name = scenario.at("name").as_string();
        const ScenarioRun run = run_scenario(scenario, fixture);
        scenario_count = scenario_count + 1;
        request_count = request_count + run.requests;
        for (const std::string& failure : run.failures) {
            obduck::test::report_failure(__FILE__, __LINE__, name + "/" + failure);
        }
        for (const Divergence* divergence : run.divergences) {
            divergence_count = divergence_count + 1;
            std::printf("        KNOWN DIVERGENCE %s/%s: %s\n", divergence->scenario,
                        divergence->step, divergence->why);
        }
        // An entry for this scenario that no step met names a step the corpus no longer has.
        for (const Divergence& divergence : KNOWN_DIVERGENCES) {
            bool met = false;
            for (const Divergence* seen : run.divergences) {
                met = met || seen == &divergence;
            }
            if (name == divergence.scenario && !met && run.failures.empty()) {
                obduck::test::report_failure(__FILE__, __LINE__,
                                             name + "/" + divergence.step +
                                                 ": a recorded divergence for a step not run");
            }
        }
    }
    std::printf("        item %llu: %zu scenarios, %zu requests, %zu known divergences\n",
                static_cast<unsigned long long>(item), scenario_count, request_count,
                divergence_count);
    OBDUCK_CHECK(scenario_count > 0);
}

}  // namespace

OBDUCK_TEST(item_1_a_fresh_install_restarts_and_reports_the_object_active) {
    run_item(1);
}

OBDUCK_TEST(item_2_a_transfer_resumes_after_a_disconnect_and_after_a_reboot) {
    run_item(2);
}

OBDUCK_TEST(item_3_the_chunk_rules_at_an_advertised_512_bytes) {
    run_item(3);
}

OBDUCK_TEST(item_4_every_begin_refusal_in_order_and_the_states_that_take_no_object) {
    run_item(4);
}

OBDUCK_TEST(item_5_d085_a_commit_keeps_staging_until_the_staged_bytes_fail) {
    run_item(5);
}

OBDUCK_TEST(item_6_content_dictionary_panel_and_store_refusals_leave_the_active_object) {
    run_item(6);
}

OBDUCK_TEST(item_7_idempotent_commits) {
    run_item(7);
}

OBDUCK_TEST(item_8_abort) {
    run_item(8);
}

OBDUCK_TEST(item_9_rollback_by_reinstalling) {
    run_item(9);
}

OBDUCK_TEST(item_10_the_boot_fallback_and_the_built_in_layout) {
    run_item(10);
}

OBDUCK_TEST(item_11_a_hub_and_a_bridge_do_not_implement_the_family) {
    run_item(11);
}

OBDUCK_TEST(item_12_identify_gauge) {
    run_item(12);
}

// The tests above select by item. A scenario under any other item would run nowhere, and a
// skipped scenario looks exactly like a passing one.
OBDUCK_TEST(every_scenario_is_under_an_item_run_here) {
    const JsonValue& scenarios = corpus().at("scenarios");
    OBDUCK_CHECK(scenarios.size() > 0);
    for (std::size_t index = 0; index < scenarios.size(); index = index + 1) {
        const uint64_t item = scenarios.at(index).at("item").as_uint64();
        OBDUCK_CHECK(item >= 1 && item <= 12);
    }
}
