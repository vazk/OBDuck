// A Gauge's display bundles as product_stack assembles them (gauge_display.hpp, D-094): the boot
// order display_bundle's notes fix, driven through the real dispatcher over simulated flash.
//
// What these prove is the wiring, not the format (display_bundle's vectors) or the transaction
// (usb_protocol's tests and the object exchange corpus): a FACTORY or FAULTED Gauge considers no
// layout; a provisioned one with nothing stored is told to show its built-in layout; a commit
// changes nothing on screen until the restart, and the restart chooses it; the panel's profile,
// set after boot, is what opens the family and IdentifyGauge; IdentifyGauge's window runs on the
// injected clock; and the digest product_stack sizes holds the largest bundle the family admits.

#include "obduck/product_stack/gauge_display.hpp"
#include "obduck/provisioning/buffered_digest.hpp"
#include "obduck/provisioning/bundle.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/usb_protocol/object_messages.hpp"

#include "display_bundle_test_support.hpp"
#include "obduck_test.hpp"
#include "object_store_test_support.hpp"

#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace ds = obduck::display_bundle::test_support;
namespace os = obduck::object_store::test_support;

using obduck::product_stack::DISPLAY_DIGEST_BYTES;
using obduck::product_stack::GaugeDisplay;
using obduck::product_stack::GaugeDisplayMemory;
using obduck::usb_protocol::DetailCode;
using obduck::usb_protocol::Dispatcher;
using obduck::usb_protocol::MessageType;
using obduck::usb_protocol::StatusCode;
using obduck::vectors::JsonValue;

namespace usb = obduck::usb_protocol;

namespace {

// OBDUCK_CHECK returns from the function it is in, so the helpers that return a value report
// through this instead.
void expect(bool condition, const char* what = "a helper's encode or decode") {
    if (!condition) {
        obduck::test::report_failure(__FILE__, __LINE__, std::string("expected: ") + what);
    }
}

uint32_t g_now_ms = 0;

uint32_t test_clock() {
    return g_now_ms;
}

const uint8_t PROJECT_ID[16] = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
                                0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF};

enum class Provisioning { FACTORY, PROVISIONED, FAULTED };

std::vector<uint8_t> encode_case(const char* group, const char* name) {
    const JsonValue& cases = ds::fixture().root.at(group);
    for (std::size_t index = 0; index < cases.size(); index = index + 1) {
        if (cases.at(index).at("name").as_string() == name) {
            return ds::hex_bytes(cases.at(index).at("hex").as_string());
        }
    }
    std::abort();
}

// One answer, decoded as far as every answer goes.
struct Answer {
    bool framed = false;
    uint32_t status = 0xFFFFFFFFu;
    uint32_t detail = 0xFFFFFFFFu;
    std::vector<uint8_t> payload;
    bool restart = false;
};

// A Gauge's dispatcher over one simulated flash, rebuilt by reboot() as a power cycle rebuilds
// it, with the display wired as product_stack::start() wires it.
class Gauge {
public:
    explicit Gauge(std::size_t digest_bytes = DISPLAY_DIGEST_BYTES)
        : slots_(slot_power_),
          flash_(os::staging_flash_bytes(usb::MAX_DISPLAY_BUNDLE_BYTES), flash_power_),
          workspace_(new obduck::display_bundle::DisplayBundleWorkspace()),
          dictionary_(new obduck::gauge_ui::SignalDictionary()),
          layout_(new obduck::gauge_ui::DisplayLayout()),
          digest_buffer_(digest_bytes, 0),
          bundle_(new obduck::provisioning::Bundle()) {
        const JsonValue& device = ds::fixture().device("gauge_143_co5300");
        device_id_ = ds::hex_bytes(device.at("device_id_hex").as_string());
        hardware_ = device.at("hardware").as_string();
    }

    // A power-on: the display boots from flash, then the panel identifies (or not), then the
    // dispatcher is built with the family, as start() orders it.
    void reboot(Provisioning provisioning, uint32_t panel, const std::string* dictionary = nullptr) {
        dispatcher_.reset();
        display_.reset();
        GaugeDisplayMemory memory;
        memory.workspace = workspace_.get();
        memory.dictionary = dictionary_.get();
        memory.layout = layout_.get();
        display_.reset(new GaugeDisplay(slots_, flash_, memory, &test_clock));

        usb::DeviceState state;
        state.kind = usb::DEVICE_ROLE_GAUGE;
        state.hardware_revision.assign(hardware_.c_str());
        state.firmware_version.assign("product-stack-display-test");
        const uint8_t mac[6] = {0x24, 0x6F, 0x28, 0xAB, 0xCD, 0xEF};
        state.factory_wifi_mac.assign(mac, sizeof(mac));
        if (provisioning != Provisioning::FACTORY) {
            // D-086: a FAULTED device keeps its identities.
            state.device_id.assign(device_id_.data(), device_id_.size());
            state.project_id.assign(PROJECT_ID, sizeof(PROJECT_ID));
            state.project_revision = 1;
            const obduck::crypto::Sha256Digest& identity = ds::fixture().dictionary.identity();
            state.dictionary_sha256.assign(identity.data(), identity.size());
        }
        state.configuration_fault = provisioning == Provisioning::FAULTED;

        // The decoded bundle is handed over in every state, whole: GaugeDisplay alone decides
        // that FACTORY (no project) and FAULTED (the fault) are no configuration.
        const std::string& text = dictionary != nullptr ? *dictionary : ds::fixture().canonical;
        *bundle_ = obduck_provisioning_ProvisioningBundle_init_zero;
        expect(text.size() <= sizeof(bundle_->signal_dictionary.bytes), "a dictionary that fits");
        std::memcpy(bundle_->signal_dictionary.bytes, text.data(), text.size());
        bundle_->signal_dictionary.size = static_cast<pb_size_t>(text.size());
        display_->boot(state, bundle_.get(), hardware_.c_str());
        if (panel != usb::DISPLAY_PROFILE_UNSPECIFIED) {
            display_->set_display_profile(panel);
        }

        digest_.reset(new obduck::provisioning::BufferedSha256Digest(digest_buffer_.data(),
                                                                     digest_buffer_.size()));
        usb::DispatcherConfig config;
        config.origin = usb::TransportOrigin::LOCAL_USB;
        config.device = state;
        config.digest = digest_.get();
        config.objects = display_->service();
        dispatcher_.reset(new Dispatcher(config));
        next_request_id_ = 1;
        hello();
    }

    Answer send(MessageType type, const uint8_t* payload, std::size_t length) {
        usb::UsbHeader header;
        header.major = 1;
        header.minor = 0;
        header.message_type = static_cast<uint16_t>(type);
        header.flags = usb::FLAG_REQUEST;
        header.request_id = next_request_id_;
        next_request_id_ = next_request_id_ + 1;
        header.payload_length = static_cast<uint32_t>(length);
        std::vector<uint8_t> wire(usb::MAX_WIRE_RECORD_SIZE, 0);
        wire.resize(usb::encode_record(header, length == 0 ? nullptr : payload, length,
                                       wire.data(), wire.size()));
        usb::RecordReceiver receiver;
        usb::ReceiveOutcome request;
        for (const uint8_t byte : wire) {
            const usb::ReceiveOutcome outcome = receiver.push(byte);
            if (outcome.status != usb::ReceiveStatus::NEED_MORE) {
                request = outcome;
            }
        }
        usb::PeerContext console;
        console.role = usb::PeerRole::CONSOLE;
        console.transport_authenticated = true;
        const Dispatcher::Reply reply = dispatcher_->handle(request, console);

        Answer answer;
        answer.restart = reply.configuration_activated;
        usb::RecordReceiver reply_receiver;
        for (std::size_t index = 0; index < reply.record_length; index = index + 1) {
            const usb::ReceiveOutcome outcome = reply_receiver.push(reply.record[index]);
            if (outcome.status == usb::ReceiveStatus::RECORD) {
                answer.framed = true;
                answer.payload.assign(outcome.validation.payload,
                                      outcome.validation.payload + outcome.validation.payload_length);
            }
        }
        usb::ResponseStatus preamble;
        if (answer.framed &&
            usb::decode_response_preamble(answer.payload.data(), answer.payload.size(), preamble)) {
            answer.status = preamble.status;
            answer.detail = preamble.detail_code;
        }
        return answer;
    }

    Answer begin(const std::vector<uint8_t>& bundle, uint8_t id_byte) {
        usb::BeginObjectTransferRequest request;
        request.transaction_id.assign(transaction_id(id_byte).data(), 16);
        request.has_manifest = true;
        request.manifest = ds::manifest_for(bundle, device_id_.data(), hardware_.c_str());
        uint8_t buffer[usb::MAX_OBJECT_REQUEST_ENCODED] = {};
        std::size_t length = 0;
        expect(usb::encode_begin_object_transfer_request(request, buffer, sizeof(buffer),
                                                               length));
        return send(MessageType::BEGIN_OBJECT_TRANSFER, buffer, length);
    }

    // Begin, every chunk, commit. The commit's answer.
    Answer install(const std::vector<uint8_t>& bundle, uint8_t id_byte) {
        const Answer opened = begin(bundle, id_byte);
        if (opened.status != 0) {
            return opened;
        }
        for (std::size_t offset = 0; offset < bundle.size(); offset = offset + 1024) {
            const std::size_t length = bundle.size() - offset < 1024 ? bundle.size() - offset : 1024;
            usb::WriteObjectChunkRequest chunk;
            chunk.transaction_id.assign(transaction_id(id_byte).data(), 16);
            chunk.offset = static_cast<uint32_t>(offset);
            chunk.data.assign(bundle.data() + offset, length);
            uint8_t buffer[usb::MAX_OBJECT_REQUEST_ENCODED] = {};
            std::size_t encoded = 0;
            expect(usb::encode_write_object_chunk_request(chunk, buffer, sizeof(buffer),
                                                                encoded));
            const Answer written = send(MessageType::WRITE_OBJECT_CHUNK, buffer, encoded);
            if (written.status != 0) {
                return written;
            }
        }
        usb::CommitObjectTransferRequest commit;
        commit.transaction_id.assign(transaction_id(id_byte).data(), 16);
        commit.sha256 = ds::manifest_for(bundle, device_id_.data(), hardware_.c_str()).sha256;
        commit.encoded_size = bundle.size();
        uint8_t buffer[usb::MAX_OBJECT_REQUEST_ENCODED] = {};
        std::size_t length = 0;
        expect(usb::encode_commit_object_transfer_request(commit, buffer, sizeof(buffer),
                                                                length));
        return send(MessageType::COMMIT_OBJECT_TRANSFER, buffer, length);
    }

    Answer identify(uint32_t duration_ms) {
        usb::IdentifyGaugeRequest request;
        request.duration_ms = duration_ms;
        uint8_t buffer[16] = {};
        std::size_t length = 0;
        expect(usb::encode_identify_gauge_request(request, buffer, sizeof(buffer), length));
        return send(MessageType::IDENTIFY_GAUGE, buffer, length);
    }

    usb::GetObjectStatusResponse object_status() {
        usb::GetObjectStatusRequest request;
        request.object_type = usb::OBJECT_TYPE_DISPLAY_BUNDLE;
        uint8_t buffer[16] = {};
        std::size_t length = 0;
        expect(usb::encode_get_object_status_request(request, buffer, sizeof(buffer), length));
        const Answer answer = send(MessageType::GET_OBJECT_STATUS, buffer, length);
        usb::GetObjectStatusResponse response;
        expect(answer.status == 0, "GetObjectStatus answered OK");
        expect(usb::decode_get_object_status_response(answer.payload.data(),
                                                            answer.payload.size(), response));
        return response;
    }

    GaugeDisplay& display() {
        return *display_;
    }

    const std::vector<uint8_t>& device_id() const {
        return device_id_;
    }

    // Writes `bytes` to display slot `slot`, bypassing every check: how a test puts a bundle
    // in flash that this build would refuse. Stored as format 1, whatever the bytes say.
    void plant(uint8_t slot, const std::vector<uint8_t>& bytes, uint32_t sequence) {
        obduck::display_bundle::DisplaySlotStore raw(slots_, workspace_->slot_work,
                                                     sizeof(workspace_->slot_work));
        expect(raw.write(slot, bytes.data(), bytes.size(), sequence, 1) ==
                   obduck::provisioning::StoreError::OK,
               "a planted slot");
    }

private:
    static std::vector<uint8_t> transaction_id(uint8_t id_byte) {
        return std::vector<uint8_t>(16, id_byte);
    }

    void hello() {
        usb::HelloRequest hello;
        hello.console_protocol_major = 1;
        hello.console_protocol_minor = 0;
        hello.console_version.assign("0.1.0");
        uint8_t buffer[usb::MAX_HELLO_REQUEST_ENCODED] = {};
        std::size_t length = 0;
        usb::encode_hello_request(hello, buffer, sizeof(buffer), length);
        expect(send(MessageType::HELLO, buffer, length).status == 0, "Hello answered OK");
    }

    ds::PowerBudget slot_power_;
    ds::SimSlots slots_;
    os::PowerBudget flash_power_;
    os::SimFlash flash_;
    std::unique_ptr<obduck::display_bundle::DisplayBundleWorkspace> workspace_;
    std::unique_ptr<obduck::gauge_ui::SignalDictionary> dictionary_;
    std::unique_ptr<obduck::gauge_ui::DisplayLayout> layout_;
    std::vector<uint8_t> digest_buffer_;
    std::unique_ptr<obduck::provisioning::BufferedSha256Digest> digest_;
    // What product_stack::start() decoded from the active slot.
    std::unique_ptr<obduck::provisioning::Bundle> bundle_;
    std::unique_ptr<GaugeDisplay> display_;
    std::unique_ptr<Dispatcher> dispatcher_;
    std::vector<uint8_t> device_id_;
    std::string hardware_;
    uint32_t next_request_id_ = 1;
};

const uint32_t CO5300 = usb::DISPLAY_PROFILE_WAVESHARE_143_CO5300;

uint32_t code(StatusCode status) {
    return static_cast<uint32_t>(status);
}

uint32_t code(DetailCode detail) {
    return static_cast<uint32_t>(detail);
}

// The largest bundle the family admits: class 17's maximal, padded with an unknown field (which
// format 2 ignores, docs/14 § Display bundle format 2) to exactly MAX_DISPLAY_BUNDLE_BYTES.
std::vector<uint8_t> largest_bundle() {
    std::vector<uint8_t> bytes = encode_case("encode", "maximal");
    const std::size_t pad = usb::MAX_DISPLAY_BUNDLE_BYTES - bytes.size() - 4;   // tag 2, length 2
    expect(pad >= 128 && pad < 16384);
    bytes.push_back(0x9A);   // field 99, length-delimited
    bytes.push_back(0x06);
    bytes.push_back(static_cast<uint8_t>(0x80u | (pad & 0x7Fu)));
    bytes.push_back(static_cast<uint8_t>(pad >> 7));
    bytes.insert(bytes.end(), pad, 0x5A);
    return bytes;
}

}  // namespace

OBDUCK_TEST(a_factory_gauge_considers_no_layout_and_takes_none) {
    Gauge gauge;
    gauge.reboot(Provisioning::FACTORY, CO5300);
    OBDUCK_CHECK(!gauge.display().configured());
    OBDUCK_CHECK(gauge.display().installed_layout() == nullptr);
    // The waiting screen, not the built-in layout's notice.
    OBDUCK_CHECK(!gauge.display().built_in_layout());
    const usb::GetObjectStatusResponse status = gauge.object_status();
    OBDUCK_CHECK_EQ(status.boot_outcome, usb::OBJECT_BOOT_OUTCOME_NONE);
    OBDUCK_CHECK(!status.built_in_layout);

    const Answer begun = gauge.begin(encode_case("encode", "minimal"), 0x11);
    OBDUCK_CHECK_EQ(begun.status, code(StatusCode::WRONG_STATE));
    OBDUCK_CHECK_EQ(begun.detail, code(DetailCode::NOT_PROVISIONED));
    // IdentifyGauge needs a panel, not a configuration.
    OBDUCK_CHECK_EQ(gauge.identify(1000).status, code(StatusCode::OK));
}

OBDUCK_TEST(a_faulted_gauge_considers_no_layout_even_with_one_stored) {
    Gauge gauge;
    gauge.reboot(Provisioning::PROVISIONED, CO5300);
    OBDUCK_CHECK_EQ(gauge.install(encode_case("encode", "minimal"), 0x11).status,
                    code(StatusCode::OK));
    // D-087: the stored configuration failed validation at this boot. Its identities remain,
    // and its decoded bundle is handed over whole, but GaugeDisplay takes no configuration
    // from a FAULTED state, so nothing renders.
    gauge.reboot(Provisioning::FAULTED, CO5300);
    OBDUCK_CHECK(!gauge.display().configured());
    OBDUCK_CHECK(gauge.display().installed_layout() == nullptr);
    OBDUCK_CHECK(!gauge.display().built_in_layout());
    // docs/17 § At boot: NONE, not the stored bundle and not the built-in layout.
    const usb::GetObjectStatusResponse status = gauge.object_status();
    OBDUCK_CHECK_EQ(status.boot_outcome, usb::OBJECT_BOOT_OUTCOME_NONE);
    OBDUCK_CHECK(!status.built_in_layout);
    OBDUCK_CHECK(!status.active.present);
    const Answer begun = gauge.begin(encode_case("encode", "kind_bar"), 0x22);
    OBDUCK_CHECK_EQ(begun.detail, code(DetailCode::NOT_PROVISIONED));
}

OBDUCK_TEST(a_provisioned_gauge_with_nothing_stored_shows_its_built_in_layout) {
    Gauge gauge;
    gauge.reboot(Provisioning::PROVISIONED, CO5300);
    OBDUCK_CHECK(gauge.display().configured());
    OBDUCK_CHECK(gauge.display().installed_layout() == nullptr);
    OBDUCK_CHECK(gauge.display().built_in_layout());
    const usb::GetObjectStatusResponse status = gauge.object_status();
    OBDUCK_CHECK_EQ(status.boot_outcome, usb::OBJECT_BOOT_OUTCOME_NONE);
    OBDUCK_CHECK(status.built_in_layout);
    OBDUCK_CHECK_EQ(status.display_profile, CO5300);
}

OBDUCK_TEST(a_gauge_holding_a_format_1_bundle_shows_its_built_in_layout) {
    // D-100: a Gauge decodes one format. A Gauge reflashed with this build over a format 1
    // layout refuses it at boot and is told to show its built-in layout, with the notice
    // (D-094's fallback), until a format 2 bundle is installed.
    Gauge gauge;
    gauge.reboot(Provisioning::PROVISIONED, CO5300);
    gauge.plant(0, encode_case("refused", "format_1_bundle"), 1);

    gauge.reboot(Provisioning::PROVISIONED, CO5300);
    OBDUCK_CHECK(gauge.display().configured());
    OBDUCK_CHECK(gauge.display().installed_layout() == nullptr);
    OBDUCK_CHECK(gauge.display().built_in_layout());
    const usb::GetObjectStatusResponse status = gauge.object_status();
    OBDUCK_CHECK_EQ(status.boot_outcome, usb::OBJECT_BOOT_OUTCOME_REFUSED);
    OBDUCK_CHECK(status.boot_detail.equals("FORMAT_UNSUPPORTED"));
    OBDUCK_CHECK(status.built_in_layout);
    OBDUCK_CHECK(!status.active.present);
}

OBDUCK_TEST(a_commit_changes_nothing_on_screen_until_the_restart_chooses_it) {
    Gauge gauge;
    gauge.reboot(Provisioning::PROVISIONED, CO5300);
    const Answer committed = gauge.install(encode_case("encode", "kind_columns"),
                                           0x11);
    OBDUCK_CHECK_EQ(committed.status, code(StatusCode::OK));
    OBDUCK_CHECK(committed.restart);
    // Activation is the restart: this boot still shows what it chose.
    OBDUCK_CHECK(gauge.display().installed_layout() == nullptr);
    OBDUCK_CHECK(gauge.display().built_in_layout());

    gauge.reboot(Provisioning::PROVISIONED, CO5300);
    const obduck::gauge_ui::DisplayLayout* layout = gauge.display().installed_layout();
    OBDUCK_CHECK(layout != nullptr);
    OBDUCK_CHECK(!gauge.display().built_in_layout());
    if (layout != nullptr) {
        const JsonValue* model = nullptr;
        const JsonValue& cases = ds::fixture().root.at("encode");
        for (std::size_t index = 0; index < cases.size(); index = index + 1) {
            if (cases.at(index).at("name").as_string() == "kind_columns") {
                model = &cases.at(index).at("model");
            }
        }
        OBDUCK_CHECK(model != nullptr);
        if (model != nullptr) {
            const JsonValue& views = model->at("views");
            OBDUCK_CHECK_EQ(static_cast<std::size_t>(layout->view_count), views.size());
            OBDUCK_CHECK_EQ(static_cast<uint64_t>(layout->default_view_index),
                            model->at("default_view_index").as_uint64());
            OBDUCK_CHECK_EQ(layout->follow_group, model->at("follow_group").as_boolean());
            OBDUCK_CHECK_EQ(std::string(layout->views[0].name),
                            views.at(0).at("name").as_string());
        }
    }
    const usb::GetObjectStatusResponse status = gauge.object_status();
    OBDUCK_CHECK_EQ(status.boot_outcome, usb::OBJECT_BOOT_OUTCOME_ACTIVE);
    OBDUCK_CHECK(status.dictionary_current);
}

OBDUCK_TEST(the_panel_identifying_after_boot_is_what_opens_the_family) {
    Gauge gauge;
    gauge.reboot(Provisioning::PROVISIONED, usb::DISPLAY_PROFILE_UNSPECIFIED);
    const std::vector<uint8_t> bundle = encode_case("encode", "minimal");
    Answer begun = gauge.begin(bundle, 0x11);
    OBDUCK_CHECK_EQ(begun.status, code(StatusCode::WRONG_STATE));
    OBDUCK_CHECK_EQ(begun.detail, code(DetailCode::DISPLAY_UNAVAILABLE));
    OBDUCK_CHECK_EQ(gauge.identify(5000).detail, code(DetailCode::DISPLAY_UNAVAILABLE));
    OBDUCK_CHECK(!gauge.display().identifying());
    OBDUCK_CHECK_EQ(gauge.object_status().display_profile, usb::DISPLAY_PROFILE_UNSPECIFIED);

    // product_stack::set_display_profile(), from app_main once lvgl_init() succeeded.
    gauge.display().set_display_profile(CO5300);
    OBDUCK_CHECK_EQ(gauge.object_status().display_profile, CO5300);
    begun = gauge.begin(bundle, 0x11);
    OBDUCK_CHECK_EQ(begun.status, code(StatusCode::OK));
    OBDUCK_CHECK_EQ(gauge.identify(5000).status, code(StatusCode::OK));
}

OBDUCK_TEST(identify_gauge_shows_for_its_time_on_the_injected_clock) {
    Gauge gauge;
    gauge.reboot(Provisioning::PROVISIONED, CO5300);
    g_now_ms = 1000;
    OBDUCK_CHECK(!gauge.display().identifying());
    OBDUCK_CHECK_EQ(gauge.identify(5000).status, code(StatusCode::OK));
    g_now_ms = 5999;
    OBDUCK_CHECK(gauge.display().identifying());
    g_now_ms = 6000;
    OBDUCK_CHECK(!gauge.display().identifying());

    // Clamped by the dispatcher, and ended by 0.
    OBDUCK_CHECK_EQ(gauge.identify(120000).status, code(StatusCode::OK));
    g_now_ms = 6000 + 29999;
    OBDUCK_CHECK(gauge.display().identifying());
    OBDUCK_CHECK_EQ(gauge.identify(0).status, code(StatusCode::OK));
    OBDUCK_CHECK(!gauge.display().identifying());
    g_now_ms = 0;
}

OBDUCK_TEST(a_dictionary_that_does_not_parse_is_no_configuration) {
    Gauge gauge;
    const std::string broken = "not a canonical dictionary\n";
    gauge.reboot(Provisioning::PROVISIONED, CO5300, &broken);
    OBDUCK_CHECK(!gauge.display().configured());
    OBDUCK_CHECK(gauge.display().installed_layout() == nullptr);
    OBDUCK_CHECK(!gauge.display().built_in_layout());
}

OBDUCK_TEST(the_digest_product_stack_sizes_holds_the_largest_bundle_the_family_admits) {
    const std::vector<uint8_t> bundle = largest_bundle();
    OBDUCK_CHECK_EQ(bundle.size(), static_cast<std::size_t>(usb::MAX_DISPLAY_BUNDLE_BYTES));

    Gauge gauge;
    gauge.reboot(Provisioning::PROVISIONED, CO5300);
    const Answer committed = gauge.install(bundle, 0x11);
    OBDUCK_CHECK_EQ(committed.status, code(StatusCode::OK));
    OBDUCK_CHECK(committed.restart);

    // One byte less, and the buffered digest overflows and fails closed: every bundle of the
    // largest size would be refused at commit. The provisioning bundle's own size, which the
    // digest had before D-094, is smaller still.
    Gauge short_digest(DISPLAY_DIGEST_BYTES - 1);
    short_digest.reboot(Provisioning::PROVISIONED, CO5300);
    const Answer refused = short_digest.install(bundle, 0x11);
    OBDUCK_CHECK_EQ(refused.status, code(StatusCode::INTEGRITY_FAILED));
    OBDUCK_CHECK_EQ(refused.detail, code(DetailCode::DIGEST_MISMATCH));
    OBDUCK_CHECK(obduck_provisioning_ProvisioningBundle_size < usb::MAX_DISPLAY_BUNDLE_BYTES);
}
