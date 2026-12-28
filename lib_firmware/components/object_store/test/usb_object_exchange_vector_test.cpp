// schema/testvectors/usb_object_exchanges_v1.json on the firmware endpoint, against the
// dispatcher (D-094; docs/17 § Required vectors, step 7b item 2).
//
// Every scenario runs step by step against one Gauge built from the corpus's fixture with the
// scenario's overrides: the real dispatcher, the real flash object staging slot over simulated
// NOR flash, real SHA-256 through provisioning's BufferedSha256Digest, and a reboot that
// rebuilds all of them from the same flash, as a power cycle does. A reconnect is
// connection_reset(), which the product session calls when the line state changes. A Hub and
// a Bridge are built as MVP builds them: with no object service.
//
// What stands in for display_bundle is a fake ObjectActivator and ObjectStatusSource over two
// display slots in memory, with boot selection as docs/17 § At boot states it. It judges a
// bundle by its identity, from a verdict table written below from each corpus bundle's
// description, not by decoding it: what this runner pins is the dispatcher - the order of the
// refusals, D-085's staging rules, the restart, the cache, what is relayed - and display_bundle
// pins the format with its own vectors. A corpus bundle the table does not name fails the run.
// The corpus's own firmware runner over the real activator is the Gauge integration's (S5).
//
// How a step is read is the corpus's `how_to_run` and `comparison`. A request goes through a
// RecordReceiver byte by byte. Its answer must carry the response header, then: the status and
// detail always; an OK answer's listed fields exactly, and its whole payload byte for byte
// against `response.hex`, which is protoc's encoding (so an unlisted field cannot be present);
// a refusal's payload the preamble alone, with `human_detail_starts_with` where given. Then
// `state_after` is read from the target itself: the active and previous slots from what a
// reboot would select over the persisted slots, staging from both the dispatcher and what the
// staging flash records.

#include "obduck/object_store/flash_object_staging_store.hpp"
#include "obduck/provisioning/buffered_digest.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/usb_protocol/object_messages.hpp"
#include "obduck/usb_protocol/object_service.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"
#include "object_store_test_support.hpp"

#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace obduck::object_store;
using namespace obduck::object_store::test_support;
using namespace obduck::usb_protocol;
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
    const Sha256 sha = sha256_of(bytes);
    return hex_from_bytes(sha.data(), sha.length());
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

// --- the verdicts the fake activator gives ------------------------------------------------------

// What display_bundle would decide about each corpus bundle, from the bundle's description in
// the corpus and docs/17's tables: at install (CommitObjectTransfer outcomes) and at boot
// (§ At boot, where the panel is not checked again and a dictionary change degrades the layout
// rather than refusing it).
struct Verdict {
    const char* bundle;
    bool install_ok;
    StatusCode status;
    DetailCode detail;
    const char* reason;
    bool boot_ok;
    const char* boot_reason;
    bool dictionary_current;
};

const Verdict VERDICTS[] = {
    {"X", true, StatusCode::OK, DetailCode::NONE, "", true, "", true},
    {"Y", true, StatusCode::OK, DetailCode::NONE, "", true, "", true},
    // "A threshold outside its channel's scale: THRESHOLD_INVALID view 1 widget 1 channel 1."
    {"BAD", false, StatusCode::INVALID_ARGUMENT, DetailCode::BUNDLE_CONTENT_INVALID,
     "THRESHOLD_INVALID view 1 widget 1 channel 1", false, "THRESHOLD_INVALID", false},
    // "Compiled against another dictionary."
    {"OTHER_DICTIONARY", false, StatusCode::WRONG_STATE, DetailCode::DICTIONARY_MISMATCH,
     "DICTIONARY_MISMATCH", true, "", false},
    // "Compiled for the SH8601 panel."
    {"OTHER_PANEL", false, StatusCode::INVALID_ARGUMENT, DetailCode::WRONG_TARGET,
     "DISPLAY_PROFILE_MISMATCH", true, "", true},
    // "minimal, for another Gauge. Only a slot holds it, never a transfer."
    {"FOREIGN", false, StatusCode::INVALID_ARGUMENT, DetailCode::WRONG_TARGET, "DEVICE_MISMATCH",
     false, "DEVICE_MISMATCH", false},
};

// Bytes no corpus bundle has: they do not decode.
const Verdict UNKNOWN_BYTES = {"", false, StatusCode::INVALID_ARGUMENT,
                               DetailCode::MALFORMED_PAYLOAD, "DECODE_FAILED", false,
                               "DECODE_FAILED", false};

struct Fixture {
    std::vector<uint8_t> device_id;
    std::string hardware;
    std::vector<uint8_t> dictionary_sha256;
    uint32_t panel = 0;
    uint32_t provisioning_state = 0;
    uint32_t max_chunk_bytes = 0;
    std::vector<uint32_t> supported_formats;
    uint32_t max_encoded_bytes = 0;
    // GetObjectStatus's display values the image draws (D-100).
    DisplaySupport display_support;
    std::map<std::string, std::vector<uint8_t>> bundles;          // name -> bytes
    std::map<std::string, const Verdict*> verdict_by_sha;         // SHA-256 hex -> verdict
};

Fixture read_fixture(std::string& problem) {
    const JsonValue& device = corpus().at("fixture").at("device");
    Fixture out;
    out.device_id = device.at("device_id_hex").as_bytes_from_hex();
    out.hardware = device.at("hardware").as_string();
    out.dictionary_sha256 = device.at("dictionary_sha256_hex").as_bytes_from_hex();
    out.panel = static_cast<uint32_t>(device.at("panel").as_uint64());
    out.provisioning_state = static_cast<uint32_t>(device.at("provisioning_state").as_uint64());
    out.max_chunk_bytes = static_cast<uint32_t>(device.at("max_chunk_bytes").as_uint64());
    out.max_encoded_bytes = static_cast<uint32_t>(device.at("max_encoded_bytes").as_uint64());
    const JsonValue& formats = device.at("supported_formats");
    for (std::size_t index = 0; index < formats.size(); index = index + 1) {
        out.supported_formats.push_back(static_cast<uint32_t>(formats.at(index).as_uint64()));
    }
    const struct {
        const char* key;
        uint32_t* values;
        std::size_t capacity;
        std::size_t* count;
    } lists[] = {
        {"gauge_styles", out.display_support.gauge_styles, MAX_SUPPORTED_GAUGE_STYLES,
         &out.display_support.gauge_style_count},
        {"value_fonts", out.display_support.value_fonts, MAX_SUPPORTED_VALUE_FONTS,
         &out.display_support.value_font_count},
        {"display_units", out.display_support.display_units, MAX_SUPPORTED_DISPLAY_UNITS,
         &out.display_support.display_unit_count},
    };
    for (const auto& list : lists) {
        const JsonValue& values = device.at(list.key);
        if (values.size() > list.capacity) {
            problem += std::string("the fixture's ") + list.key + " do not fit; ";
            continue;
        }
        for (std::size_t index = 0; index < values.size(); index = index + 1) {
            list.values[index] = static_cast<uint32_t>(values.at(index).as_uint64());
        }
        *list.count = values.size();
    }
    out.display_support.present = true;
    if (static_cast<uint32_t>(device.at("kind").as_uint64()) != DEVICE_ROLE_GAUGE) {
        problem += "the fixture device is not a Gauge; ";
    }
    if (out.max_encoded_bytes != MAX_DISPLAY_BUNDLE_BYTES) {
        problem += "the fixture's max_encoded_bytes is not this build's; ";
    }

    // Every bundle the corpus carries has a verdict here, its bytes hash to its stated SHA-256,
    // and every verdict names a bundle the corpus carries.
    const JsonValue& bundles = corpus().at("bundles");
    std::size_t named = 0;
    for (const Verdict& verdict : VERDICTS) {
        if (!bundles.has(verdict.bundle)) {
            problem += std::string("the verdict table names ") + verdict.bundle +
                       ", which the corpus does not carry; ";
            continue;
        }
        const JsonValue& bundle = bundles.at(verdict.bundle);
        const std::vector<uint8_t> bytes = bundle.at("hex").as_bytes_from_hex();
        if (sha_hex(bytes) != bundle.at("sha256_hex").as_string() ||
            bytes.size() != bundle.at("encoded_size").as_uint64()) {
            problem += std::string("bundle ") + verdict.bundle + " is not its stated SHA-256 and size; ";
        }
        out.bundles[verdict.bundle] = bytes;
        out.verdict_by_sha[sha_hex(bytes)] = &verdict;
        named = named + 1;
    }
    if (named != bundles.size()) {
        problem += "the corpus carries a bundle the verdict table does not judge; ";
    }
    return out;
}

const Verdict& verdict_of(const Fixture& fixture, const std::vector<uint8_t>& bytes) {
    const auto found = fixture.verdict_by_sha.find(sha_hex(bytes));
    return found == fixture.verdict_by_sha.end() ? UNKNOWN_BYTES : *found->second;
}

// --- the fake display: two slots and their boot selection ------------------------------------

// What survives a power cut besides the staging flash. A slot is intact when its digest, which
// a commit writes last, is valid; a torn slot is skipped at boot.
struct DisplaySlots {
    struct Slot {
        bool intact = false;
        std::vector<uint8_t> bytes;
        uint32_t sequence = 0;
    };
    Slot slots[2];
    bool fail_next_write = false;

    int newest() const {
        int best = -1;
        for (int index = 0; index < 2; index = index + 1) {
            if (slots[index].intact &&
                (best < 0 || slots[index].sequence > slots[best].sequence)) {
                best = index;
            }
        }
        return best;
    }
};

// docs/17 § At boot: the intact slots newest first, the first acceptable one used. A slot
// holding another Gauge's bundle is ignored ("they are ignored"): it is never the refused slot
// that makes a boot FELL_BACK or REFUSED, and with only such slots nothing is stored for this
// device, NONE, with the detail naming the rule that set the first aside.
struct Selection {
    int active = -1;
    int previous = -1;
    uint32_t outcome = OBJECT_BOOT_OUTCOME_NONE;
    std::string detail;
    bool dictionary_current = false;
};

bool is_foreign(const Verdict& verdict) {
    return std::strcmp(verdict.boot_reason, "DEVICE_MISMATCH") == 0;
}

Selection select_at_boot(const Fixture& fixture, const DisplaySlots& display, bool provisioned) {
    Selection selection;
    const int newest = display.newest();
    if (!provisioned || newest < 0) {
        return selection;   // FACTORY considers no layout; nothing stored is NONE
    }
    const int order[2] = {newest, 1 - newest};
    const Verdict* first_refused = nullptr;
    const Verdict* first_foreign = nullptr;
    for (const int slot : order) {
        if (!display.slots[slot].intact) {
            continue;
        }
        const Verdict& verdict = verdict_of(fixture, display.slots[slot].bytes);
        if (verdict.boot_ok) {
            selection.active = slot;
            break;
        }
        if (is_foreign(verdict)) {
            first_foreign = first_foreign != nullptr ? first_foreign : &verdict;
        } else if (first_refused == nullptr) {
            first_refused = &verdict;
        }
    }
    if (selection.active >= 0) {
        const int other = 1 - selection.active;
        const bool other_ok = display.slots[other].intact &&
                              verdict_of(fixture, display.slots[other].bytes).boot_ok;
        selection.previous = other_ok ? other : -1;
        selection.outcome = first_refused != nullptr ? OBJECT_BOOT_OUTCOME_FELL_BACK
                                                     : OBJECT_BOOT_OUTCOME_ACTIVE;
        selection.detail = first_refused != nullptr ? first_refused->boot_reason : "";
        selection.dictionary_current =
            verdict_of(fixture, display.slots[selection.active].bytes).dictionary_current;
    } else if (first_refused != nullptr) {
        selection.outcome = OBJECT_BOOT_OUTCOME_REFUSED;
        selection.detail = first_refused->boot_reason;
    } else {
        selection.detail = first_foreign != nullptr ? first_foreign->boot_reason : "";
    }
    return selection;
}

// Stands in for display_bundle's activator: judges by the verdict table, keeps the object in
// the slot not in use, and fails the write when the runner asks.
class FakeActivator : public ObjectActivator {
public:
    FakeActivator(const Fixture& fixture, DisplaySlots& display, int in_use, uint32_t panel)
        : fixture_(fixture), display_(display), in_use_(in_use), panel_(panel) {}

    ObjectActivationResult activate(const ObjectStagingStore& staging, std::size_t length,
                                    const ObjectManifest& manifest) override {
        (void)manifest;
        calls = calls + 1;
        std::vector<uint8_t> bytes(length, 0);
        ObjectActivationResult result;
        if (length == 0 || !staging.read(0, bytes.data(), length)) {
            result.status = StatusCode::INTERNAL_ERROR;
            result.reason = "STAGING_READ_FAILED";
            // As display_bundle's: nothing examined the bytes, so staging is kept (D-099).
            result.bytes_examined = false;
            return result;
        }
        if (in_use_ >= 0 && display_.slots[in_use_].bytes == bytes) {
            result.already_active = true;
            return result;
        }
        // As display_bundle's: a panel that did not identify refuses on the device's state,
        // which keeps staging (D-085). The active object's bytes again needed none.
        if (panel_ == DISPLAY_PROFILE_UNSPECIFIED) {
            result.status = StatusCode::WRONG_STATE;
            result.detail_code = static_cast<uint32_t>(DetailCode::DISPLAY_UNAVAILABLE);
            result.reason = "DISPLAY_UNAVAILABLE";
            result.bytes_examined = false;
            return result;
        }
        const Verdict& verdict = verdict_of(fixture_, bytes);
        if (!verdict.install_ok) {
            result.status = verdict.status;
            result.detail_code = static_cast<uint32_t>(verdict.detail);
            result.reason = verdict.reason;
            return result;
        }
        // Never the slot on screen.
        int target = 0;
        if (in_use_ >= 0) {
            target = 1 - in_use_;
        } else if (display_.slots[0].intact &&
                   (!display_.slots[1].intact ||
                    display_.slots[1].sequence < display_.slots[0].sequence)) {
            target = 1;
        }
        DisplaySlots::Slot& slot = display_.slots[target];
        const uint32_t sequence =
            1 + (display_.newest() >= 0 ? display_.slots[display_.newest()].sequence : 0);
        slot.intact = false;   // erased first
        slot.bytes.clear();
        if (display_.fail_next_write) {
            display_.fail_next_write = false;
            result.status = StatusCode::INTERNAL_ERROR;
            result.detail_code = static_cast<uint32_t>(DetailCode::CONFIGURATION_STORE_FAILED);
            result.reason = "SLOT_WRITE_FAILED";
            return result;
        }
        slot.bytes = bytes;
        slot.sequence = sequence;
        slot.intact = true;
        in_use_ = target;
        result.activated = true;
        return result;
    }

    bool matches_active(const Sha256& sha256, uint64_t encoded_size) const override {
        if (in_use_ < 0) {
            return false;
        }
        const std::vector<uint8_t>& bytes = display_.slots[in_use_].bytes;
        return sha256.equals(sha256_of(bytes)) && encoded_size == bytes.size();
    }

    int calls = 0;

private:
    const Fixture& fixture_;
    DisplaySlots& display_;
    int in_use_ = -1;
    uint32_t panel_ = 0;
};

class FakeStatus : public ObjectStatusSource {
public:
    FakeStatus(const Fixture& fixture, const DisplaySlots& display, const Selection& selection,
               uint32_t panel, bool provisioned)
        : fixture_(fixture),
          display_(display),
          selection_(selection),
          panel_(panel),
          provisioned_(provisioned) {}

    bool accepts(uint32_t object_type) const override {
        return object_type == OBJECT_TYPE_DISPLAY_BUNDLE;
    }

    void object_status(uint32_t object_type, ObjectStatus& out) const override {
        (void)object_type;
        out = ObjectStatus();
        for (const uint32_t format : fixture_.supported_formats) {
            if (out.supported_format_count < MAX_SUPPORTED_OBJECT_FORMATS) {
                out.supported_formats[out.supported_format_count] = format;
                out.supported_format_count = out.supported_format_count + 1;
            }
        }
        out.max_encoded_bytes = fixture_.max_encoded_bytes;
        stored(selection_.active, out.active);
        stored(selection_.previous, out.previous);
        out.boot_outcome = selection_.outcome;
        out.boot_detail.assign(selection_.detail.c_str());
        out.has_display = true;
        out.display_profile = panel_;
        out.dictionary_current = selection_.dictionary_current;
        // docs/17 § At boot: the built-in layout is a provisioned Gauge's. FACTORY and FAULTED
        // render nothing.
        out.built_in_layout = provisioned_ && selection_.active < 0;
        out.display_support = fixture_.display_support;
    }

private:
    void stored(int slot, StoredObjectStatus& out) const {
        if (slot < 0) {
            return;
        }
        out.present = true;
        out.sha256 = sha256_of(display_.slots[slot].bytes);
        out.encoded_size = display_.slots[slot].bytes.size();
        out.format_version = SUPPORTED_DISPLAY_BUNDLE_FORMAT;
    }

    const Fixture& fixture_;
    const DisplaySlots& display_;
    // What this boot selected. A commit in this boot changes what the next boot selects, not
    // what this one reports: the restart is what starts using it.
    Selection selection_;
    uint32_t panel_ = 0;
    bool provisioned_ = false;
};

class FakeIdentify : public IdentifyTarget {
public:
    explicit FakeIdentify(bool panel_running) : panel_running_(panel_running) {}
    bool identify(uint32_t duration_ms) override {
        last_duration_ms = duration_ms;
        return panel_running_;
    }
    uint32_t last_duration_ms = 0;

private:
    bool panel_running_ = false;
};

// --- the target ------------------------------------------------------------------------------

struct Device {
    uint32_t kind = DEVICE_ROLE_GAUGE;
    uint32_t provisioning_state = PROVISIONING_STATE_PROVISIONED;
    uint32_t panel = 0;
    uint32_t max_chunk_bytes = 0;

    bool provisioned() const {
        return provisioning_state == PROVISIONING_STATE_PROVISIONED;
    }
};

// One boot: what the Gauge builds from flash at power-on.
class Boot {
public:
    Boot(const Fixture& fixture, const Device& device, SimFlash& flash, DisplaySlots& display)
        : staging_(flash, fixture.max_encoded_bytes),
          digest_buffer_(fixture.max_encoded_bytes, 0),
          digest_(digest_buffer_.data(), digest_buffer_.size()),
          selection_(select_at_boot(fixture, display, device.provisioned())),
          activator_(fixture, display, selection_.active, device.panel),
          status_(fixture, display, selection_, device.panel, device.provisioned()),
          identify_(device.panel != DISPLAY_PROFILE_UNSPECIFIED) {
        staging_.boot();

        DeviceState state;
        state.kind = device.kind;
        state.hardware_revision.assign(fixture.hardware.c_str());
        state.firmware_version.assign("object-exchange-vector-test");
        state.dictionary_sha256.assign(fixture.dictionary_sha256.data(),
                                       fixture.dictionary_sha256.size());
        if (device.provisioning_state != PROVISIONING_STATE_FACTORY) {
            state.device_id.assign(fixture.device_id.data(), fixture.device_id.size());
            const uint8_t project[16] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
                                         0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF};
            state.project_id.assign(project, sizeof(project));
            state.project_revision = 1;
        }
        state.configuration_fault = device.provisioning_state == PROVISIONING_STATE_FAULTED;

        DispatcherConfig config;
        config.origin = TransportOrigin::LOCAL_USB;
        config.device = state;
        config.digest = &digest_;
        // MVP: only a Gauge serves the family; a Hub and a Bridge are built without it.
        if (device.kind == DEVICE_ROLE_GAUGE) {
            config.objects.staging = &staging_;
            config.objects.activator = &activator_;
            config.objects.status = &status_;
            config.objects.identify = &identify_;
            config.max_object_chunk_bytes = device.max_chunk_bytes;
        }
        dispatcher_.reset(new Dispatcher(config));
    }

    Dispatcher& dispatcher() {
        return *dispatcher_;
    }

    const FlashObjectStagingStore& staging() const {
        return staging_;
    }

private:
    FlashObjectStagingStore staging_;
    std::vector<uint8_t> digest_buffer_;
    obduck::provisioning::BufferedSha256Digest digest_;
    Selection selection_;
    FakeActivator activator_;
    FakeStatus status_;
    FakeIdentify identify_;
    std::unique_ptr<Dispatcher> dispatcher_;
};

class Target {
public:
    Target(const Fixture& fixture, const Device& device)
        : fixture_(fixture),
          device_(device),
          flash_(staging_flash_bytes(fixture.max_encoded_bytes), power_) {
        boot_.reset(new Boot(fixture_, device_, flash_, display_));
    }

    void reconnect() {
        dispatcher().connection_reset();
    }

    void reboot() {
        boot_.reset();
        boot_.reset(new Boot(fixture_, device_, flash_, display_));
    }

    // A restart into a device whose properties changed, such as a panel that did not start.
    void reboot(const Device& device) {
        device_ = device;
        reboot();
    }

    const Device& device() const {
        return device_;
    }

    Dispatcher& dispatcher() {
        return boot_->dispatcher();
    }

    const FlashObjectStagingStore& staging() const {
        return boot_->staging();
    }

    SimFlash& flash() {
        return flash_;
    }

    DisplaySlots& display() {
        return display_;
    }

    // What the next boot would select from the persisted slots.
    Selection persisted() const {
        return select_at_boot(fixture_, display_, device_.provisioned());
    }

    std::string slot_sha(int slot) const {
        return slot < 0 ? std::string() : sha_hex(display_.slots[slot].bytes);
    }

private:
    const Fixture& fixture_;
    Device device_;
    PowerBudget power_;
    SimFlash flash_;
    DisplaySlots display_;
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
        nested.supported("supported", actual.display_support);
        nested.finish();
    }

    // DisplayObjectStatus.supported: null means absent.
    void supported(const char* name, const DisplaySupport& actual) {
        if (!take(name)) {
            return;
        }
        const JsonValue& want = expected_.at(name);
        if (want.is_null() || !actual.present) {
            if (want.is_null() != !actual.present) {
                fail(name, actual.present ? "present, expected absent" : "absent, expected present");
            }
            return;
        }
        FieldCheck nested(want, path_ + "." + name, errors_);
        nested.numbers("gauge_styles", actual.gauge_styles, actual.gauge_style_count);
        nested.numbers("value_fonts", actual.value_fonts, actual.value_font_count);
        nested.numbers("display_units", actual.display_units, actual.display_unit_count);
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
    const std::string active = target.slot_sha(persisted.active);
    const std::string previous = target.slot_sha(persisted.previous);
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

// A scenario's `device`, or a reboot's: the properties it names change, the rest stay.
void apply_overrides(Device& device, const JsonValue& overrides, std::string& problem) {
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
}

Device device_for(const Fixture& fixture, const JsonValue& overrides, std::string& problem) {
    Device device;
    device.provisioning_state = fixture.provisioning_state;
    device.panel = fixture.panel;
    device.max_chunk_bytes = fixture.max_chunk_bytes;
    apply_overrides(device, overrides, problem);
    return device;
}

struct ScenarioRun {
    std::size_t steps = 0;
    std::size_t requests = 0;
    std::vector<std::string> failures;
};

std::string trimmed(const std::string& errors) {
    return errors.size() >= 2 ? errors.substr(0, errors.size() - 2) : errors;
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
            if (!errors.empty()) {
                run.failures.push_back(step.at("name").as_string() + ": " + trimmed(errors));
            }
            continue;
        }

        if (known_keys(step, {"op", "state_after", "note", "offset", "which", "bundle",
                              "device"}) != step.size()) {
            errors += "the op holds a key this runner does not read; ";
        }
        if (op == "hello") {
            if (!say_hello(target.dispatcher(), errors)) {
                errors += "Hello was not answered OK; ";
            }
        } else if (op == "reconnect") {
            target.reconnect();
        } else if (op == "reboot") {
            if (step.has("device")) {
                // how_to_run: these properties change from this restart on.
                Device changed = target.device();
                apply_overrides(changed, step.at("device"), errors);
                target.reboot(changed);
            } else {
                target.reboot();
            }
        } else if (op == "corrupt_staged_byte") {
            const std::size_t offset = static_cast<std::size_t>(step.at("offset").as_uint64());
            target.flash().invert_byte(OBJECT_STAGING_METADATA_SECTORS * FLASH_SECTOR + offset);
        } else if (op == "fail_next_store_write") {
            target.display().fail_next_write = true;
        } else if (op == "replace_slot") {
            const int newest = target.display().newest();
            const auto bundle = fixture.bundles.find(step.at("bundle").as_string());
            if (step.at("which").as_string() != "newest" || newest < 0 ||
                bundle == fixture.bundles.end()) {
                errors += "a slot replacement this runner cannot make; ";
            } else {
                target.display().slots[newest].bytes = bundle->second;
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
    for (std::size_t index = 0; index < scenarios.size(); index = index + 1) {
        const JsonValue& scenario = scenarios.at(index);
        if (scenario.at("item").as_uint64() != item) {
            continue;
        }
        const ScenarioRun run = run_scenario(scenario, fixture);
        scenario_count = scenario_count + 1;
        request_count = request_count + run.requests;
        for (const std::string& failure : run.failures) {
            obduck::test::report_failure(__FILE__, __LINE__,
                                         scenario.at("name").as_string() + "/" + failure);
        }
    }
    std::printf("        item %llu: %zu scenarios, %zu requests\n",
                static_cast<unsigned long long>(item), scenario_count, request_count);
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
