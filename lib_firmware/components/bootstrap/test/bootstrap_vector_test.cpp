// Vector class 12, the V1 provisioning bootstrap, run against device C's firmware (D-096).
//
// docs/14-wire-format.md § "V1 provisioning bootstrap - frozen" takes effect for an endpoint
// once it passes schema/testvectors/provisioning_bootstrap_v1.json. srp6a_test.cpp and
// srp_server_test.cpp run the file's SRP section; this runner runs everything else: the
// constants, the key schedule, every frame and sealed record byte for byte, fragmentation,
// reassembly and malformed frames, all twelve device scenarios frame by frame, and the
// requester's seven cases. The file was generated from the documents, not from this code, so
// agreeing with it is evidence and not a round trip.

#include "obduck/bootstrap/device.hpp"
#include "obduck/bootstrap/frame.hpp"
#include "obduck/bootstrap/record.hpp"
#include "obduck/bootstrap/requester.hpp"

#include "obduck/srp6a/host_random.h"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace bs = obduck::bootstrap;

using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;
using Bytes = std::vector<uint8_t>;

// OBDUCK_CHECK_EQ, naming where in the vector file the mismatch is.
#define CHECK_EQ_IN(context, actual, expected)                                       \
    do {                                                                             \
        const auto check_actual = (actual);                                          \
        const auto check_expected = (expected);                                      \
        if (!(check_actual == check_expected)) {                                     \
            std::fprintf(stderr, "  in %s\n", std::string(context).c_str());         \
        }                                                                            \
        OBDUCK_CHECK_EQ(check_actual, check_expected);                               \
    } while (false)

namespace {

const JsonValue& vector_file() {
    static const JsonValue document = load_vector("provisioning_bootstrap_v1.json");
    return document;
}

Bytes bytes_of(const JsonValue& object, const char* key) {
    return object.at(key).as_bytes_from_hex();
}

std::vector<Bytes> frames_of(const JsonValue& list) {
    std::vector<Bytes> frames;
    for (std::size_t index = 0; index < list.size(); ++index) {
        frames.push_back(list.at(index).as_bytes_from_hex());
    }
    return frames;
}

std::vector<std::string> hex_list(const JsonValue& list) {
    std::vector<std::string> out;
    for (std::size_t index = 0; index < list.size(); ++index) {
        out.push_back(list.at(index).as_string());
    }
    return out;
}

std::string joined(const std::vector<std::string>& items) {
    std::string out;
    for (const std::string& item : items) {
        out += "\n    " + item;
    }
    return out;
}

bs::SessionId session_id_of(const Bytes& bytes) {
    bs::SessionId session_id = {};
    if (bytes.size() != session_id.size()) {
        std::fprintf(stderr, "a session_id of %zu bytes\n", bytes.size());
        std::abort();
    }
    std::memcpy(session_id.data(), bytes.data(), session_id.size());
    return session_id;
}

bs::SessionId vector_session_id() {
    return session_id_of(bytes_of(vector_file().at("constants").at("visual_identifier"), "session_id_hex"));
}

obduck::link::Address mac_of(const std::string& text) {
    obduck::link::Address mac = {};
    unsigned values[6] = {};
    if (std::sscanf(text.c_str(), "%x:%x:%x:%x:%x:%x", &values[0], &values[1], &values[2], &values[3],
                    &values[4], &values[5]) != 6) {
        std::fprintf(stderr, "not a MAC: %s\n", text.c_str());
        std::abort();
    }
    for (std::size_t index = 0; index < mac.size(); ++index) {
        mac[index] = static_cast<uint8_t>(values[index]);
    }
    return mac;
}

const JsonValue& srp_case(const std::string& name) {
    const JsonValue& cases = vector_file().at("srp").at("cases");
    for (std::size_t index = 0; index < cases.size(); ++index) {
        if (cases.at(index).at("name").as_string() == name) {
            return cases.at(index);
        }
    }
    std::fprintf(stderr, "no SRP case %s\n", name.c_str());
    std::abort();
}

const JsonValue& key_schedule_of(const std::string& srp_case_name) {
    const JsonValue& schedules = vector_file().at("key_schedule");
    for (std::size_t index = 0; index < schedules.size(); ++index) {
        if (schedules.at(index).at("srp_case").as_string() == srp_case_name) {
            return schedules.at(index);
        }
    }
    std::fprintf(stderr, "no key schedule for %s\n", srp_case_name.c_str());
    std::abort();
}

Bytes padded_b(const JsonValue& srp) {
    Bytes b = bytes_of(srp, "B_min_hex");
    Bytes padded(bs::GROUP_BYTES - b.size(), 0);
    padded.insert(padded.end(), b.begin(), b.end());
    return padded;
}

obduck::crypto::AeadKey aead_key_of(const Bytes& bytes) {
    obduck::crypto::AeadKey key = {};
    std::memcpy(key.data(), bytes.data(), key.size());
    return key;
}

bs::Kind kind_named(const std::string& name) {
    const JsonValue& kinds = vector_file().at("constants").at("kinds");
    return static_cast<bs::Kind>(kinds.at(name).as_uint64());
}

std::vector<std::string> fragment_hex(bs::Kind kind, const bs::SessionId& session_id, uint16_t seq,
                                      const Bytes& message) {
    std::vector<std::string> frames;
    const std::size_t total = bs::fragment_count(message.size());
    for (std::size_t index = 0; index < total; ++index) {
        uint8_t frame[bs::MAX_FRAME_BYTES] = {};
        const std::size_t length =
            bs::write_fragment(frame, sizeof(frame), kind, session_id, seq, message.data(), message.size(), index);
        frames.push_back(hex_from_bytes(frame, length));
    }
    return frames;
}

// Reassembles `frames`; empty when no message completes.
std::string reassembled_hex(const std::vector<Bytes>& frames) {
    static bs::Reassembler reassembler;
    reassembler.reset();
    std::string out;
    for (const Bytes& frame : frames) {
        if (reassembler.accept(frame.data(), frame.size()) == bs::Reassembler::Result::COMPLETE) {
            out = hex_from_bytes(reassembler.message(), reassembler.message_length());
        }
    }
    return out;
}

struct SentFrame {
    obduck::link::Address to;
    std::string hex;
};

class RecordingSink : public bs::FrameSink {
public:
    void send_frame(const obduck::link::Address& to, const uint8_t* frame, std::size_t length) override {
        sent.push_back(SentFrame{to, hex_from_bytes(frame, length)});
    }

    std::vector<SentFrame> sent;
};

// No scenario carries a product record or an envelope, so C must never reach the handler.
class UnreachedHandler : public bs::InnerHandler {
public:
    std::size_t handle_inner(const uint8_t*, std::size_t, uint8_t*, std::size_t) override {
        calls = calls + 1;
        return 0;
    }

    std::size_t calls = 0;
};

const char HW_REV[] = "waveshare-amoled-1.43";

bs::Discovery gauge_discovery() {
    bs::Discovery discovery;
    discovery.suite = bs::SUITE_SRP6A_3072_SHA512;
    discovery.device_role = 3;
    discovery.capabilities = 0;
    discovery.hw_rev_length = static_cast<uint8_t>(sizeof(HW_REV) - 1);
    std::memcpy(discovery.hw_rev, HW_REV, sizeof(HW_REV) - 1);
    return discovery;
}

bs::WindowConfig window_config(const JsonValue& device) {
    bs::WindowConfig config;
    config.session_id = session_id_of(bytes_of(device, "session_id_hex"));
    const std::string code = device.at("code_ascii").as_string();
    std::memcpy(config.code, code.data(), sizeof(config.code));
    const Bytes salt = bytes_of(device, "salt_hex");
    std::memcpy(config.salt, salt.data(), sizeof(config.salt));
    config.discovery = gauge_discovery();
    return config;
}

// Scripts every b a scenario's C will draw, in order; a null list scripts none.
void script_b_draws(const JsonValue& draws) {
    static const uint8_t NONE[1] = {0};
    Bytes script;
    if (!draws.is_null()) {
        for (std::size_t index = 0; index < draws.size(); ++index) {
            const Bytes draw = draws.at(index).as_bytes_from_hex();
            script.insert(script.end(), draw.begin(), draw.end());
        }
    }
    obduck_srp6a_host_random_script(script.empty() ? NONE : script.data(), script.size());
}

// Big enough for a device and its buffers without putting ~10 KB on the test's stack.
UnreachedHandler g_handler;
bs::BootstrapDevice g_device(g_handler);

}  // namespace

OBDUCK_TEST(the_constants_are_this_codes) {
    const JsonValue& constants = vector_file().at("constants");
    OBDUCK_CHECK_EQ(vector_file().at("wire_format_class").as_uint64(), static_cast<uint64_t>(12));
    OBDUCK_CHECK_EQ(constants.at("magic").as_uint64(), static_cast<uint64_t>(bs::MAGIC));
    OBDUCK_CHECK_EQ(constants.at("major").as_uint64(), static_cast<uint64_t>(bs::MAJOR));
    OBDUCK_CHECK_EQ(constants.at("minor").as_uint64(), static_cast<uint64_t>(bs::MINOR));
    OBDUCK_CHECK_EQ(constants.at("header_bytes").as_uint64(), static_cast<uint64_t>(bs::HEADER_BYTES));
    OBDUCK_CHECK_EQ(constants.at("fragment_bytes").as_uint64(), static_cast<uint64_t>(bs::FRAGMENT_BYTES));
    OBDUCK_CHECK_EQ(constants.at("max_fragments").as_uint64(), static_cast<uint64_t>(bs::MAX_FRAGMENTS));
    OBDUCK_CHECK_EQ(constants.at("max_message_bytes").as_uint64(), static_cast<uint64_t>(bs::MAX_MESSAGE_BYTES));
    OBDUCK_CHECK_EQ(constants.at("max_frame_bytes").as_uint64(), static_cast<uint64_t>(bs::MAX_FRAME_BYTES));
    OBDUCK_CHECK_EQ(constants.at("suite").as_uint64(), static_cast<uint64_t>(bs::SUITE_SRP6A_3072_SHA512));

    const JsonValue& kinds = constants.at("kinds");
    OBDUCK_CHECK_EQ(kinds.size(), static_cast<std::size_t>(7));
    OBDUCK_CHECK_EQ(kinds.at("DISCOVERY").as_uint64(), static_cast<uint64_t>(bs::Kind::DISCOVERY));
    OBDUCK_CHECK_EQ(kinds.at("PAKE_START").as_uint64(), static_cast<uint64_t>(bs::Kind::PAKE_START));
    OBDUCK_CHECK_EQ(kinds.at("PAKE_CHALLENGE").as_uint64(), static_cast<uint64_t>(bs::Kind::PAKE_CHALLENGE));
    OBDUCK_CHECK_EQ(kinds.at("PAKE_PROOF").as_uint64(), static_cast<uint64_t>(bs::Kind::PAKE_PROOF));
    OBDUCK_CHECK_EQ(kinds.at("PAKE_CONFIRM").as_uint64(), static_cast<uint64_t>(bs::Kind::PAKE_CONFIRM));
    OBDUCK_CHECK_EQ(kinds.at("PAKE_REJECT").as_uint64(), static_cast<uint64_t>(bs::Kind::PAKE_REJECT));
    OBDUCK_CHECK_EQ(kinds.at("SEALED").as_uint64(), static_cast<uint64_t>(bs::Kind::SEALED));

    const JsonValue& reasons = constants.at("reject_reasons");
    OBDUCK_CHECK_EQ(reasons.size(), static_cast<std::size_t>(5));
    OBDUCK_CHECK_EQ(reasons.at("WRONG_PROOF").as_uint64(), static_cast<uint64_t>(bs::RejectReason::WRONG_PROOF));
    OBDUCK_CHECK_EQ(reasons.at("LOCKED_OUT").as_uint64(), static_cast<uint64_t>(bs::RejectReason::LOCKED_OUT));
    OBDUCK_CHECK_EQ(reasons.at("UNSUPPORTED_SUITE").as_uint64(),
                    static_cast<uint64_t>(bs::RejectReason::UNSUPPORTED_SUITE));
    OBDUCK_CHECK_EQ(reasons.at("BAD_STATE").as_uint64(), static_cast<uint64_t>(bs::RejectReason::BAD_STATE));
    OBDUCK_CHECK_EQ(reasons.at("BAD_PUBLIC_VALUE").as_uint64(),
                    static_cast<uint64_t>(bs::RejectReason::BAD_PUBLIC_VALUE));

    const JsonValue& inner = constants.at("inner_types");
    OBDUCK_CHECK_EQ(inner.at("ERROR").as_uint64(), static_cast<uint64_t>(bs::InnerType::ERROR));
    OBDUCK_CHECK_EQ(inner.at("PRODUCT_RECORD").as_uint64(), static_cast<uint64_t>(bs::InnerType::PRODUCT_RECORD));
    OBDUCK_CHECK_EQ(inner.at("E2E_ENVELOPE").as_uint64(), static_cast<uint64_t>(bs::InnerType::E2E_ENVELOPE));
    const JsonValue& errors = constants.at("inner_errors");
    OBDUCK_CHECK_EQ(errors.at("UNSUPPORTED_INNER_TYPE").as_uint64(),
                    static_cast<uint64_t>(bs::InnerError::UNSUPPORTED_INNER_TYPE));
    OBDUCK_CHECK_EQ(errors.at("MALFORMED_INNER").as_uint64(), static_cast<uint64_t>(bs::InnerError::EMPTY_INNER));
    const JsonValue& directions = constants.at("directions");
    OBDUCK_CHECK_EQ(directions.at("console_to_device").as_uint64(),
                    static_cast<uint64_t>(bs::Direction::CONSOLE_TO_DEVICE));
    OBDUCK_CHECK_EQ(directions.at("device_to_console").as_uint64(),
                    static_cast<uint64_t>(bs::Direction::DEVICE_TO_CONSOLE));

    OBDUCK_CHECK_EQ(constants.at("window_ms").as_uint64(), bs::WINDOW_MS);
    OBDUCK_CHECK_EQ(constants.at("transaction_ms").as_uint64(), bs::TRANSACTION_MS);
    OBDUCK_CHECK_EQ(constants.at("max_failed_proofs").as_uint64(), static_cast<uint64_t>(bs::MAX_FAILED_PROOFS));
    OBDUCK_CHECK_EQ(constants.at("pake_start_per_1000_ms").as_uint64(),
                    static_cast<uint64_t>(bs::PAKE_STARTS_PER_RATE_WINDOW));
    OBDUCK_CHECK_EQ(bs::PAKE_START_RATE_WINDOW_MS, static_cast<uint64_t>(1000));

    const JsonValue& labels = constants.at("labels_ascii");
    OBDUCK_CHECK_EQ(std::string(bs::TRANSCRIPT_LABEL), labels.at("transcript").as_string());
    OBDUCK_CHECK_EQ(std::string(bs::CONSOLE_TO_DEVICE_LABEL), labels.at("console_to_device").as_string());
    OBDUCK_CHECK_EQ(std::string(bs::DEVICE_TO_CONSOLE_LABEL), labels.at("device_to_console").as_string());

    char shown[4] = {};
    bs::visual_identifier(vector_session_id(), shown);
    OBDUCK_CHECK_EQ(std::string(shown, sizeof(shown)),
                    constants.at("visual_identifier").at("shown").as_string());
}

OBDUCK_TEST(every_key_schedule_derives_th_prk_and_both_keys) {
    const JsonValue& schedules = vector_file().at("key_schedule");
    OBDUCK_CHECK_EQ(schedules.size(), static_cast<std::size_t>(4));
    for (std::size_t index = 0; index < schedules.size(); ++index) {
        const JsonValue& schedule = schedules.at(index);
        const std::string name = schedule.at("srp_case").as_string();
        const JsonValue& srp = srp_case(name);
        const Bytes salt = bytes_of(srp, "salt_hex");
        const Bytes a = bytes_of(srp, "A_hex");
        const Bytes b = padded_b(srp);
        const Bytes m1 = bytes_of(srp, "M1_hex");
        const Bytes m2 = bytes_of(srp, "M2_hex");
        const Bytes key = bytes_of(srp, "K_hex");

        bs::Transcript transcript;
        transcript.session_id = session_id_of(bytes_of(schedule, "session_id_hex"));
        transcript.suite = static_cast<uint8_t>(schedule.at("suite").as_uint64());
        transcript.salt = salt.data();
        transcript.a = a.data();
        transcript.b = b.data();
        transcript.m1 = m1.data();
        transcript.m2 = m2.data();
        obduck::crypto::Sha256Digest th;
        bs::transcript_hash(transcript, th);
        CHECK_EQ_IN("key_schedule " + name, hex_from_bytes(th.data(), th.size()), schedule.at("TH_hex").as_string());

        bs::SessionKeys keys;
        obduck::crypto::Sha256Digest prk;
        OBDUCK_CHECK(bs::derive_session_keys(th, key.data(), keys, &prk));
        CHECK_EQ_IN("key_schedule " + name, hex_from_bytes(prk.data(), prk.size()), schedule.at("prk_hex").as_string());
        CHECK_EQ_IN("key_schedule " + name, hex_from_bytes(keys.console_to_device.data(), 32),
                    schedule.at("k_c2d_hex").as_string());
        CHECK_EQ_IN("key_schedule " + name, hex_from_bytes(keys.device_to_console.data(), 32),
                    schedule.at("k_d2c_hex").as_string());
    }
}

OBDUCK_TEST(every_frame_fragments_and_reassembles_byte_for_byte) {
    const JsonValue& frames = vector_file().at("frames");
    OBDUCK_CHECK_EQ(frames.size(), static_cast<std::size_t>(12));
    const bs::SessionId session_id = vector_session_id();
    for (std::size_t index = 0; index < frames.size(); ++index) {
        const JsonValue& entry = frames.at(index);
        const std::string name = "frames " + entry.at("name").as_string();
        const Bytes message = bytes_of(entry, "message_hex");
        CHECK_EQ_IN(name, static_cast<uint64_t>(message.size()), entry.at("message_length").as_uint64());
        const uint16_t seq = static_cast<uint16_t>(entry.at("seq").as_uint64());
        const std::vector<std::string> expected = hex_list(entry.at("frames_hex"));
        CHECK_EQ_IN(name, joined(fragment_hex(kind_named(entry.at("kind").as_string()), session_id, seq, message)),
                    joined(expected));
        CHECK_EQ_IN(name, reassembled_hex(frames_of(entry.at("frames_hex"))), entry.at("message_hex").as_string());

        if (entry.at("kind").as_string() == "DISCOVERY") {
            bs::Discovery discovery;
            OBDUCK_CHECK(bs::parse_discovery(message.data(), message.size(), discovery));
            uint8_t body[64] = {};
            const std::size_t length = bs::encode_discovery(discovery, body, sizeof(body));
            CHECK_EQ_IN(name, hex_from_bytes(body, length), entry.at("message_hex").as_string());
        }
    }
}

OBDUCK_TEST(c_broadcasts_the_window_open_discovery_and_stops_at_confirm) {
    const JsonValue& entry = vector_file().at("frames").at(0);
    OBDUCK_CHECK_EQ(entry.at("name").as_string(), std::string("discovery_at_window_open"));
    const JsonValue& device = vector_file().at("scenarios").at(0).at("device");
    script_b_draws(JsonValue());
    OBDUCK_CHECK(g_device.open_window(window_config(device), 1000));

    RecordingSink sink;
    g_device.poll(1000, sink);
    OBDUCK_CHECK_EQ(sink.sent.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK(sink.sent.at(0).to == obduck::link::ADDRESS_BROADCAST);
    OBDUCK_CHECK_EQ(sink.sent.at(0).hex, entry.at("frames_hex").at(0).as_string());
    g_device.poll(1499, sink);
    OBDUCK_CHECK_EQ(sink.sent.size(), static_cast<std::size_t>(1));
    g_device.poll(1500, sink);
    OBDUCK_CHECK_EQ(sink.sent.size(), static_cast<std::size_t>(2));

    // Run the reference handshake; DISCOVERY stops at PAKE_CONFIRM.
    const JsonValue& scenario = vector_file().at("scenarios").at(0);
    script_b_draws(device.at("b_draws_hex"));
    const obduck::link::Address mac = mac_of(scenario.at("steps").at(0).at("from_mac").as_string());
    for (std::size_t step = 0; step < 2; ++step) {
        for (const Bytes& frame : frames_of(scenario.at("steps").at(step).at("in"))) {
            g_device.receive(frame.data(), frame.size(), mac, 1600 + step, sink);
        }
    }
    OBDUCK_CHECK(g_device.state() == bs::DeviceState::CONFIRMED);
    const std::size_t sent = sink.sent.size();
    g_device.poll(3000, sink);
    OBDUCK_CHECK_EQ(sink.sent.size(), sent);
    g_device.cancel();
    OBDUCK_CHECK(g_device.state() == bs::DeviceState::CLOSED);
}

OBDUCK_TEST(every_sealed_record_seals_opens_and_fragments_byte_for_byte) {
    const JsonValue& sealed = vector_file().at("sealed");
    const JsonValue& schedule = key_schedule_of(sealed.at("keys_from_srp_case").as_string());
    const obduck::crypto::AeadKey c2d = aead_key_of(bytes_of(schedule, "k_c2d_hex"));
    const obduck::crypto::AeadKey d2c = aead_key_of(bytes_of(schedule, "k_d2c_hex"));
    const bs::SessionId session_id = vector_session_id();
    const JsonValue& cases = sealed.at("cases");
    OBDUCK_CHECK_EQ(cases.size(), static_cast<std::size_t>(4));
    static uint8_t out[bs::MAX_MESSAGE_BYTES];
    static uint8_t inner[bs::MAX_INNER_BYTES];
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const std::string name = "sealed " + entry.at("name").as_string();
        const bool to_device = entry.at("direction").as_string() == "console_to_device";
        CHECK_EQ_IN(name, entry.at("key").as_string(), std::string(to_device ? "k_c2d" : "k_d2c"));
        const obduck::crypto::AeadKey& key = to_device ? c2d : d2c;
        const obduck::crypto::AeadKey& other_key = to_device ? d2c : c2d;
        const bs::Direction direction = to_device ? bs::Direction::CONSOLE_TO_DEVICE : bs::Direction::DEVICE_TO_CONSOLE;
        const uint16_t seq = static_cast<uint16_t>(entry.at("seq").as_uint64());

        obduck::crypto::AeadNonce nonce;
        bs::record_nonce(direction, seq, nonce);
        CHECK_EQ_IN(name, hex_from_bytes(nonce.data(), nonce.size()), entry.at("nonce_hex").as_string());
        uint8_t aad[bs::HEADER_BYTES] = {};
        bs::write_header(aad, bs::Kind::SEALED, session_id, seq, 0, 1);
        CHECK_EQ_IN(name, hex_from_bytes(aad, bs::AAD_BYTES), entry.at("aad_hex").as_string());

        const Bytes plain = bytes_of(entry, "inner_hex");
        const std::size_t length = bs::seal_record(key, direction, seq, aad, plain.data(), plain.size(), out, sizeof(out));
        CHECK_EQ_IN(name, hex_from_bytes(out, length), entry.at("sealed_hex").as_string());
        const Bytes sealed_bytes = bytes_of(entry, "sealed_hex");
        CHECK_EQ_IN(name, joined(fragment_hex(bs::Kind::SEALED, session_id, seq, sealed_bytes)),
                    joined(hex_list(entry.at("frames_hex"))));

        // Opened from the frames, as a receiver meets it: reassembled, with the frame's AAD.
        static bs::Reassembler reassembler;
        reassembler.reset();
        bs::Reassembler::Result result = bs::Reassembler::Result::INCOMPLETE;
        for (const Bytes& frame : frames_of(entry.at("frames_hex"))) {
            result = reassembler.accept(frame.data(), frame.size());
        }
        CHECK_EQ_IN(name, static_cast<int>(result), static_cast<int>(bs::Reassembler::Result::COMPLETE));
        std::size_t inner_length = 0;
        OBDUCK_CHECK(bs::open_record(key, direction, seq, reassembler.aad(), reassembler.message(),
                                     reassembler.message_length(), inner, inner_length));
        CHECK_EQ_IN(name, hex_from_bytes(inner, inner_length), entry.at("inner_hex").as_string());
        // The other direction's key, or the other direction's nonce, does not open it.
        OBDUCK_CHECK(!bs::open_record(other_key, direction, seq, reassembler.aad(), reassembler.message(),
                                      reassembler.message_length(), inner, inner_length));
        const bs::Direction reflected =
            to_device ? bs::Direction::DEVICE_TO_CONSOLE : bs::Direction::CONSOLE_TO_DEVICE;
        OBDUCK_CHECK(!bs::open_record(key, reflected, seq, reassembler.aad(), reassembler.message(),
                                      reassembler.message_length(), inner, inner_length));

        // A product record's payload is the vector's protoc encoding, after the inner type and
        // the 16-byte docs/17 header.
        if (entry.has("usb_payload")) {
            const std::string payload = entry.at("usb_payload").at("payload_hex").as_string();
            const std::string inner_hex = entry.at("inner_hex").as_string();
            CHECK_EQ_IN(name, inner_hex.substr(2 + 32), payload);
        }
    }
}

OBDUCK_TEST(the_sender_fragments_every_length_and_refuses_one_over_ten_fragments) {
    const JsonValue& sender = vector_file().at("fragmentation").at("sender");
    OBDUCK_CHECK_EQ(sender.size(), static_cast<std::size_t>(5));
    const bs::SessionId session_id = vector_session_id();
    for (std::size_t index = 0; index < sender.size(); ++index) {
        const JsonValue& entry = sender.at(index);
        const std::size_t length = static_cast<std::size_t>(entry.at("message_length").as_uint64());
        const std::string name = "fragmentation.sender " + std::to_string(length);
        // The vector's message pattern, (13 i + 1) mod 256, which the frames it lists show.
        Bytes message(length);
        for (std::size_t at = 0; at < length; ++at) {
            message[at] = static_cast<uint8_t>((at * 13 + 1) & 0xFF);
        }
        if (entry.at("frag_total").is_null()) {
            CHECK_EQ_IN(name, bs::fragment_count(length), static_cast<std::size_t>(0));
            uint8_t frame[bs::MAX_FRAME_BYTES] = {};
            CHECK_EQ_IN(name, bs::write_fragment(frame, sizeof(frame), bs::Kind::SEALED, session_id, 7, message.data(),
                                                 message.size(), 0),
                        static_cast<std::size_t>(0));
            continue;
        }
        const std::vector<std::string> frames = fragment_hex(bs::Kind::SEALED, session_id, 7, message);
        CHECK_EQ_IN(name, static_cast<uint64_t>(frames.size()), entry.at("frag_total").as_uint64());
        const JsonValue& lengths = entry.at("fragment_lengths");
        for (std::size_t at = 0; at < frames.size(); ++at) {
            CHECK_EQ_IN(name, static_cast<uint64_t>(frames.at(at).size() / 2 - bs::HEADER_BYTES),
                        lengths.at(at).as_uint64());
        }
        if (!entry.at("frames_hex").is_null()) {
            CHECK_EQ_IN(name, joined(frames), joined(hex_list(entry.at("frames_hex"))));
        }
        std::vector<Bytes> raw;
        for (const std::string& hex : frames) {
            raw.push_back(obduck::vectors::require_bytes_from_hex(hex));
        }
        CHECK_EQ_IN(name, reassembled_hex(raw), hex_from_bytes(message));
    }
}

OBDUCK_TEST(every_reassembly_case_completes_or_does_not_as_the_vector_says) {
    const JsonValue& cases = vector_file().at("fragmentation").at("reassembly");
    OBDUCK_CHECK_EQ(cases.size(), static_cast<std::size_t>(6));
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const std::string expected = entry.at("message_hex").is_null() ? std::string() : entry.at("message_hex").as_string();
        CHECK_EQ_IN("reassembly " + entry.at("name").as_string(), reassembled_hex(frames_of(entry.at("frames_hex"))),
                    expected);
    }
}

OBDUCK_TEST(every_malformed_frame_is_dropped_and_leaves_the_message_in_progress) {
    const JsonValue& cases = vector_file().at("fragmentation").at("malformed");
    OBDUCK_CHECK_EQ(cases.size(), static_cast<std::size_t>(8));
    const JsonValue& in_order = vector_file().at("fragmentation").at("reassembly").at(0);
    const std::vector<Bytes> two = frames_of(in_order.at("frames_hex"));
    static bs::Reassembler reassembler;
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const std::string name = "malformed " + entry.at("name").as_string();
        const Bytes frame = bytes_of(entry, "frame_hex");
        bs::FrameHeader header;
        CHECK_EQ_IN(name, bs::parse_frame(frame.data(), frame.size(), header) == bs::FrameError::NONE, false);

        // Between the two fragments of a good message, the malformed frame changes nothing.
        reassembler.reset();
        OBDUCK_CHECK(reassembler.accept(two.at(0).data(), two.at(0).size()) == bs::Reassembler::Result::INCOMPLETE);
        CHECK_EQ_IN(name, static_cast<int>(reassembler.accept(frame.data(), frame.size())),
                    static_cast<int>(bs::Reassembler::Result::MALFORMED));
        CHECK_EQ_IN(name, static_cast<int>(reassembler.accept(two.at(1).data(), two.at(1).size())),
                    static_cast<int>(bs::Reassembler::Result::COMPLETE));
        CHECK_EQ_IN(name, hex_from_bytes(reassembler.message(), reassembler.message_length()),
                    in_order.at("message_hex").as_string());
    }
}

namespace {

// Each scenario's own post-condition, from its description, beyond the frames.
void check_after_scenario(const std::string& name) {
    if (name == "three_wrong_proofs_close_the_window") {
        CHECK_EQ_IN(name, std::string(bs::device_state_name(g_device.state())), std::string("LOCKED_OUT"));
        CHECK_EQ_IN(name, static_cast<int>(g_device.failed_proofs()), 3);
    } else if (name == "the_window_closes_at_120_s") {
        CHECK_EQ_IN(name, std::string(bs::device_state_name(g_device.state())), std::string("CLOSED"));
    } else if (name == "the_transaction_closes_300_s_after_confirm") {
        CHECK_EQ_IN(name, std::string(bs::device_state_name(g_device.state())), std::string("CLOSED"));
        CHECK_EQ_IN(name, g_device.has_session_keys(), false);
    } else if (name == "public_values_outside_the_group_are_refused") {
        CHECK_EQ_IN(name, static_cast<int>(g_device.failed_proofs()), 0);
    } else if (name == "messages_out_of_state_draw_bad_state") {
        CHECK_EQ_IN(name, static_cast<int>(g_device.failed_proofs()), 0);
        CHECK_EQ_IN(name, std::string(bs::device_state_name(g_device.state())), std::string("CONFIRMED"));
    }
}

}  // namespace

OBDUCK_TEST(every_scenario_runs_frame_by_frame_through_device_c) {
    const JsonValue& scenarios = vector_file().at("scenarios");
    OBDUCK_CHECK_EQ(scenarios.size(), static_cast<std::size_t>(12));
    for (std::size_t index = 0; index < scenarios.size(); ++index) {
        const JsonValue& scenario = scenarios.at(index);
        const std::string name = scenario.at("name").as_string();
        const JsonValue& device = scenario.at("device");
        script_b_draws(device.at("b_draws_hex"));
        g_handler.calls = 0;
        OBDUCK_CHECK(g_device.open_window(window_config(device), 0));

        const JsonValue& steps = scenario.at("steps");
        for (std::size_t at = 0; at < steps.size(); ++at) {
            const JsonValue& step = steps.at(at);
            const std::string context = "scenario " + name + " step " + step.at("step").as_string();
            const obduck::link::Address from = mac_of(step.at("from_mac").as_string());
            const uint64_t now = step.at("at_ms").as_uint64();
            RecordingSink sink;
            for (const Bytes& frame : frames_of(step.at("in"))) {
                g_device.receive(frame.data(), frame.size(), from, now, sink);
            }
            std::vector<std::string> sent;
            for (const SentFrame& frame : sink.sent) {
                CHECK_EQ_IN(context, frame.to == from, true);
                sent.push_back(frame.hex);
            }
            CHECK_EQ_IN(context, joined(sent), joined(hex_list(step.at("out"))));
        }
        // Every scripted b was drawn, and no other: a draw past the script aborts the test.
        CHECK_EQ_IN("scenario " + name, obduck_srp6a_host_random_remaining(), static_cast<std::size_t>(0));
        CHECK_EQ_IN("scenario " + name, g_handler.calls, static_cast<std::size_t>(0));
        check_after_scenario(name);
        g_device.cancel();
    }
}

OBDUCK_TEST(every_requester_case_is_refused_or_accepted_as_the_vector_says) {
    const JsonValue& cases = vector_file().at("requester");
    OBDUCK_CHECK_EQ(cases.size(), static_cast<std::size_t>(7));
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const std::string name = "requester " + entry.at("name").as_string();
        const std::string expect = entry.at("expect").as_string();
        const std::string verdict = expect.substr(0, expect.find(':'));

        if (entry.has("challenge_message_hex")) {
            const Bytes message = bytes_of(entry, "challenge_message_hex");
            CHECK_EQ_IN(name, verdict, std::string("abort"));
            CHECK_EQ_IN(name, bs::challenge_acceptable(message.data(), message.size()), false);
        } else if (entry.has("confirm_message_hex")) {
            const JsonValue& srp = srp_case(entry.at("srp_case").as_string());
            const Bytes salt = bytes_of(srp, "salt_hex");
            const Bytes a = bytes_of(srp, "A_hex");
            const Bytes b = padded_b(srp);
            const Bytes m1 = bytes_of(srp, "M1_hex");
            const Bytes key = bytes_of(srp, "K_hex");
            bs::RequesterAttempt attempt;
            attempt.session_id = vector_session_id();
            attempt.salt = salt.data();
            attempt.a = a.data();
            attempt.b = b.data();
            attempt.m1 = m1.data();
            attempt.srp_key = key.data();
            const Bytes message = bytes_of(entry, "confirm_message_hex");
            bs::SessionKeys keys;
            CHECK_EQ_IN(name, verdict, std::string("abort"));
            CHECK_EQ_IN(name, bs::accept_confirm(attempt, message.data(), message.size(), keys), false);
            // "No key is derived."
            CHECK_EQ_IN(name, hex_from_bytes(keys.console_to_device.data(), 32), std::string(64, '0'));
            CHECK_EQ_IN(name, hex_from_bytes(keys.device_to_console.data(), 32), std::string(64, '0'));

            // The genuine M2 is accepted and keys exactly the key schedule.
            const Bytes genuine = bytes_of(srp, "M2_hex");
            OBDUCK_CHECK(bs::accept_confirm(attempt, genuine.data(), genuine.size(), keys));
            const JsonValue& schedule = key_schedule_of(entry.at("srp_case").as_string());
            CHECK_EQ_IN(name, hex_from_bytes(keys.console_to_device.data(), 32), schedule.at("k_c2d_hex").as_string());
            CHECK_EQ_IN(name, hex_from_bytes(keys.device_to_console.data(), 32), schedule.at("k_d2c_hex").as_string());
        } else if (entry.has("outstanding_seq")) {
            const Bytes frame = bytes_of(entry, "frame_hex");
            const uint16_t outstanding = static_cast<uint16_t>(entry.at("outstanding_seq").as_uint64());
            CHECK_EQ_IN(name, verdict, std::string("ignore"));
            CHECK_EQ_IN(name, bs::response_for_outstanding(outstanding, frame.data(), frame.size()), false);
            bs::FrameHeader header;
            OBDUCK_CHECK(bs::parse_frame(frame.data(), frame.size(), header) == bs::FrameError::NONE);
            OBDUCK_CHECK(bs::response_for_outstanding(header.seq, frame.data(), frame.size()));
        } else {
            const Bytes frame = bytes_of(entry, "frame_hex");
            bs::Discovery discovery;
            const bs::DiscoveryVerdict got = bs::check_discovery(frame.data(), frame.size(), discovery);
            if (verdict == "refuse to start") {
                CHECK_EQ_IN(name, std::string(bs::discovery_verdict_name(got)), std::string("INCOMPATIBLE_MAJOR"));
            } else {
                CHECK_EQ_IN(name, verdict, std::string("accept"));
                CHECK_EQ_IN(name, std::string(bs::discovery_verdict_name(got)), std::string("ACCEPT"));
                CHECK_EQ_IN(name, std::string(discovery.hw_rev, discovery.hw_rev_length), std::string(HW_REV));
            }
        }
    }

    // The positive control for the B range: the reference challenge is acceptable.
    const Bytes reference = bytes_of(vector_file().at("frames").at(3), "message_hex");
    OBDUCK_CHECK_EQ(vector_file().at("frames").at(3).at("name").as_string(), std::string("pake_challenge"));
    OBDUCK_CHECK(bs::challenge_acceptable(reference.data(), reference.size()));
}
