// Wire-format class 11, the Console <-> Gauge management envelope, run against a Gauge's
// GaugeManagement (docs/14-wire-format.md section "V1 end-to-end envelopes - frozen"; D-097,
// D-098).
//
// Every case of schema/testvectors/management_envelope_v1.json runs as its how_to_run block says:
//
//   kdf        derive_management_keys from the inputs gives the salt, the PRK and both keys.
//   envelopes  each byte-exact envelope seals from its body to header_hex, ciphertext_hex, tag_hex
//              and envelope_hex, and opens back to body_hex. A Console -> Gauge body decodes to
//              its fields; a Gauge -> Console body encodes from its fields to body_hex.
//   scenarios  each boot step boots the Gauge, and each request step delivers envelope_hex at
//              its uptime. The answer is compared with `expect`: a plain CommandResult, or a
//              sealed envelope of the expected kind under the device -> Console key, whose body
//              is compared field by field (every schema field, listed or default) and whose
//              status and detail match their names. Then the Gauge's state against state_after.
//              A step with a body sealed under a key the file gives is resealed and must give
//              envelope_hex.
//
// The Gauge starts from the fixture: a partial configuration at its revision whose manifest
// SHA-256 is base_configuration_sha256, with no manager peer. Every mismatch is reported with
// its scenario and step, and the run goes on.

#include "envelope_vector_support.hpp"

#include "obduck/e2e_envelope/keys.hpp"
#include "obduck/gauge_management/gauge_management.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include "admin.pb.h"
#include "control.pb.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace obduck;
using obduck::e2e_envelope::Answer;
using obduck::e2e_envelope::AnswerKind;
using obduck::e2e_envelope::Id;
using obduck::e2e_envelope::test_support::ChallengeDraws;
using obduck::e2e_envelope::test_support::check_plain_answer;
using obduck::e2e_envelope::test_support::check_reseal;
using obduck::e2e_envelope::test_support::FieldMatcher;
using obduck::e2e_envelope::test_support::id_from_hex;
using obduck::e2e_envelope::test_support::key_from_hex;
using obduck::e2e_envelope::test_support::NonceDraws;
using obduck::e2e_envelope::test_support::open_sealed_answer;
using obduck::e2e_envelope::test_support::root_from_hex;
using obduck::e2e_envelope::test_support::StepCheck;
using obduck::e2e_envelope::test_support::u32_at;
using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

namespace {

const JsonValue& corpus() {
    static const JsonValue document = load_vector("management_envelope_v1.json");
    return document;
}

// The keys the Gauge is given: derived from the kdf inputs, as the firmware derives them.
gauge_management::ManagementKeys derived_keys() {
    const JsonValue& inputs = corpus().at("kdf").at("inputs");
    gauge_management::ManagementKeys keys;
    gauge_management::derive_management_keys(root_from_hex(inputs.at("device_management_root_hex")),
                                             id_from_hex(inputs.at("project_id_hex")),
                                             id_from_hex(inputs.at("device_id_hex")), keys);
    return keys;
}

// The keys the runner seals and opens with: the file's, so a derivation defect shows in every
// scenario and not only in the KDF case.
gauge_management::ManagementKeys corpus_keys() {
    const JsonValue& expected = corpus().at("kdf").at("expected");
    gauge_management::ManagementKeys keys;
    keys.console_to_device = key_from_hex(expected.at("mgmt_c2d_hex"));
    keys.device_to_console = key_from_hex(expected.at("mgmt_d2c_hex"));
    return keys;
}

// The key a vector names, or false for one the file does not give (a key derived for another
// Gauge from a root the fixture does not carry).
bool named_key(const std::string& name, crypto::AeadKey& key_out) {
    const gauge_management::ManagementKeys keys = corpus_keys();
    if (name == "mgmt_c2d") {
        key_out = keys.console_to_device;
    } else if (name == "mgmt_d2c") {
        key_out = keys.device_to_console;
    } else {
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// Field comparison, one function per message, every schema field
// ---------------------------------------------------------------------------------------------

void compare_challenge(const JsonValue& expected, const obduck_admin_ManagementChallenge& actual,
                       std::vector<std::string>& problems) {
    FieldMatcher match(expected, "", problems);
    match.bytes("challenge_id", actual.challenge_id.size, actual.challenge_id.bytes);
    match.bytes("boot_nonce", actual.boot_nonce.size, actual.boot_nonce.bytes);
    match.number("project_revision", actual.project_revision);
    match.number("uptime_us", actual.uptime_us);
    match.number("expires_uptime_us", actual.expires_uptime_us);
    match.finish();
}

void compare_request(const JsonValue& expected, const obduck_admin_ManagementRequest& actual,
                     std::vector<std::string>& problems) {
    FieldMatcher match(expected, "", problems);
    match.bytes("challenge_id", actual.challenge_id.size, actual.challenge_id.bytes);
    match.bytes("boot_nonce", actual.boot_nonce.size, actual.boot_nonce.bytes);
    match.number("current_revision", actual.current_revision);
    match.number("next_revision", actual.next_revision);
    match.bytes("transaction_id", actual.transaction_id.size, actual.transaction_id.bytes);
    match.bytes("base_configuration_sha256", actual.base_configuration_sha256.size,
                actual.base_configuration_sha256.bytes);
    if (match.message("install_manager_peer",
                      actual.which_op == obduck_admin_ManagementRequest_install_manager_peer_tag)) {
        const obduck_admin_InstallManagerPeer& peer = actual.op.install_manager_peer;
        FieldMatcher inner(match.sub("install_manager_peer"),
                           match.sub_prefix("install_manager_peer"), problems);
        inner.bytes("hub_device_id", peer.hub_device_id.size, peer.hub_device_id.bytes);
        inner.bytes("hub_mac", peer.hub_mac.size, peer.hub_mac.bytes);
        inner.number("hub_logical_address", peer.hub_logical_address);
        inner.bytes("a_to_c_pair_root", peer.a_to_c_pair_root.size, peer.a_to_c_pair_root.bytes);
        inner.finish();
    }
    match.finish();
}

void compare_result(const JsonValue& expected, const obduck_admin_ManagementResult& actual,
                    std::vector<std::string>& problems) {
    FieldMatcher match(expected, "", problems);
    match.bytes("challenge_id", actual.challenge_id.size, actual.challenge_id.bytes);
    match.bytes("transaction_id", actual.transaction_id.size, actual.transaction_id.bytes);
    match.number("status", static_cast<uint64_t>(actual.status));
    match.number("detail_code", actual.detail_code);
    match.number("project_revision", actual.project_revision);
    match.boolean("already_applied", actual.already_applied);
    match.finish();
}

template <typename BytesField>
void put_bytes(BytesField& field, const JsonValue& object, const char* name) {
    if (!object.has(name)) {
        return;
    }
    const std::vector<uint8_t> bytes = object.at(name).as_bytes_from_hex();
    field.size = static_cast<pb_size_t>(bytes.size() <= sizeof(field.bytes) ? bytes.size() : 0);
    std::memcpy(field.bytes, bytes.data(), field.size);
}

uint64_t number_or_zero(const JsonValue& object, const char* name) {
    return object.has(name) ? object.at(name).as_uint64() : 0;
}

void compare_body(const std::string& message, const JsonValue& fields,
                  const std::vector<uint8_t>& body, std::vector<std::string>& problems) {
    if (message == "obduck.admin.ManagementChallengeRequest") {
        obduck_admin_ManagementChallengeRequest decoded =
            obduck_admin_ManagementChallengeRequest_init_zero;
        if (!e2e_envelope::decode_body(obduck_admin_ManagementChallengeRequest_fields, body.data(),
                                       body.size(), &decoded)) {
            problems.push_back("the body does not decode");
        }
        FieldMatcher empty(fields, "", problems);
        empty.finish();
    } else if (message == "obduck.admin.ManagementChallenge") {
        obduck_admin_ManagementChallenge decoded = obduck_admin_ManagementChallenge_init_zero;
        if (!e2e_envelope::decode_body(obduck_admin_ManagementChallenge_fields, body.data(),
                                       body.size(), &decoded)) {
            problems.push_back("the body does not decode");
            return;
        }
        compare_challenge(fields, decoded, problems);
    } else if (message == "obduck.admin.ManagementRequest") {
        obduck_admin_ManagementRequest decoded = obduck_admin_ManagementRequest_init_zero;
        if (!e2e_envelope::decode_body(obduck_admin_ManagementRequest_fields, body.data(),
                                       body.size(), &decoded)) {
            problems.push_back("the body does not decode");
            return;
        }
        compare_request(fields, decoded, problems);
    } else if (message == "obduck.admin.ManagementResult") {
        obduck_admin_ManagementResult decoded = obduck_admin_ManagementResult_init_zero;
        if (!e2e_envelope::decode_body(obduck_admin_ManagementResult_fields, body.data(),
                                       body.size(), &decoded)) {
            problems.push_back("the body does not decode");
            return;
        }
        compare_result(fields, decoded, problems);
    } else {
        problems.push_back("no comparator for " + message);
    }
}

// The Gauge -> Console bodies, encoded from their fields as GaugeManagement encodes them.
bool encode_answer_body(const std::string& message, const JsonValue& fields,
                        std::vector<uint8_t>& out) {
    uint8_t buffer[e2e_envelope::MAX_BODY_BYTES] = {};
    std::size_t length = 0;
    bool ok = false;
    if (message == "obduck.admin.ManagementChallenge") {
        obduck_admin_ManagementChallenge body = obduck_admin_ManagementChallenge_init_zero;
        put_bytes(body.challenge_id, fields, "challenge_id");
        put_bytes(body.boot_nonce, fields, "boot_nonce");
        body.project_revision = static_cast<uint32_t>(number_or_zero(fields, "project_revision"));
        body.uptime_us = number_or_zero(fields, "uptime_us");
        body.expires_uptime_us = number_or_zero(fields, "expires_uptime_us");
        ok = e2e_envelope::encode_body(obduck_admin_ManagementChallenge_fields, &body, buffer,
                                       sizeof(buffer), length);
    } else if (message == "obduck.admin.ManagementResult") {
        obduck_admin_ManagementResult body = obduck_admin_ManagementResult_init_zero;
        put_bytes(body.challenge_id, fields, "challenge_id");
        put_bytes(body.transaction_id, fields, "transaction_id");
        body.status = static_cast<obduck_ctl_StatusCode>(number_or_zero(fields, "status"));
        body.detail_code = static_cast<uint32_t>(number_or_zero(fields, "detail_code"));
        body.project_revision = static_cast<uint32_t>(number_or_zero(fields, "project_revision"));
        body.already_applied = fields.has("already_applied") && fields.at("already_applied").as_boolean();
        ok = e2e_envelope::encode_body(obduck_admin_ManagementResult_fields, &body, buffer,
                                       sizeof(buffer), length);
    }
    out.assign(buffer, buffer + length);
    return ok;
}

// ---------------------------------------------------------------------------------------------
// One scenario's Gauge
// ---------------------------------------------------------------------------------------------

struct GaugeUnderTest {
    GaugeUnderTest()
        : challenge_ids(corpus().at("fixture").at("challenge_tag").as_string()),
          keys(corpus_keys()),
          project_id(id_from_hex(corpus().at("fixture").at("project_id_hex"))),
          gauge_id(id_from_hex(corpus().at("fixture").at("gauge_id_hex"))),
          gauge(new gauge_management::GaugeManagement(project_id, gauge_id, derived_keys(), nonces,
                                                      challenge_ids)) {
        const JsonValue& fixture = corpus().at("fixture");
        gauge_management::ManagementState state;
        state.active_revision = u32_at(fixture, "active_project_revision");
        const std::vector<uint8_t> base = fixture.at("base_configuration_sha256_hex").as_bytes_from_hex();
        std::memcpy(state.configuration_sha256.data(), base.data(), state.configuration_sha256.size());
        state.has_manager_peer = false;
        gauge->set_state(state);
    }

    NonceDraws nonces;
    ChallengeDraws challenge_ids;
    // The file's keys, which open the Gauge's answers.
    gauge_management::ManagementKeys keys;
    Id project_id;
    Id gauge_id;
    std::unique_ptr<gauge_management::GaugeManagement> gauge;
};

void check_sealed(StepCheck& check, const std::string& where, GaugeUnderTest& rig,
                  const JsonValue& expect, const Answer& answer) {
    const uint8_t expected_kind = static_cast<uint8_t>(u32_at(expect, "kind"));
    std::vector<uint8_t> body;
    StepCheck envelope_check(where + ": sealed answer");
    if (!open_sealed_answer(envelope_check, answer,
                            static_cast<uint8_t>(e2e_envelope::Purpose::MANAGEMENT), expected_kind,
                            rig.project_id, rig.gauge_id, rig.keys.device_to_console,
                            rig.keys.console_to_device, body)) {
        return;
    }
    std::string message;
    if (expected_kind == e2e_envelope::KIND_MANAGEMENT_CHALLENGE) {
        message = "obduck.admin.ManagementChallenge";
    } else if (expected_kind == e2e_envelope::KIND_MANAGEMENT_RESULT) {
        message = "obduck.admin.ManagementResult";
    }
    std::vector<std::string> problems;
    compare_body(message, expect.at("body"), body, problems);
    check.fail_all(problems);

    if (expect.has("status")) {
        const JsonValue& constants = corpus().at("constants");
        const JsonValue& fields = expect.at("body");
        check.equal("status (named " + expect.at("status").as_string() + ")",
                    u32_at(fields, "status"),
                    u32_at(constants.at("status_codes"), expect.at("status").as_string().c_str()));
        check.equal("detail_code (named " + expect.at("detail").as_string() + ")",
                    u32_at(fields, "detail_code"),
                    u32_at(constants.at("detail_codes"), expect.at("detail").as_string().c_str()));
    }
}

void check_state(StepCheck& check, const JsonValue& expected, GaugeUnderTest& rig) {
    const gauge_management::ManagementState& state = rig.gauge->state();
    check.equal("active_revision", state.active_revision, u32_at(expected, "active_revision"));
    const JsonValue& peer = expected.at("manager_peer");
    if (peer.is_null()) {
        check.equal("manager peer present", state.has_manager_peer, false);
    } else {
        check.equal("manager peer present", state.has_manager_peer, true);
        check.equal<std::string>("manager peer",
                                 hex_from_bytes(state.manager_peer.hub_device_id.data(), 16),
                                 peer.as_string());
    }
}

std::size_t g_steps = 0;
std::size_t g_resealed = 0;
std::size_t g_reseal_skipped = 0;

void run_scenario(const JsonValue& scenario) {
    GaugeUnderTest rig;
    const std::string name = scenario.at("name").as_string();
    const JsonValue& steps = scenario.at("steps");
    for (std::size_t index = 0; index < steps.size(); index = index + 1) {
        const JsonValue& step = steps.at(index);
        if (step.at("op").as_string() == "boot") {
            const std::vector<uint8_t> nonce = step.at("boot_nonce_hex").as_bytes_from_hex();
            e2e_envelope::BootNonce boot_nonce = {};
            std::memcpy(boot_nonce.data(), nonce.data(), boot_nonce.size());
            StepCheck check(name + " step " + test::describe_value(index) + " (boot)");
            check.equal("boot accepted", rig.gauge->boot(boot_nonce), true);
            continue;
        }
        const std::string where = name + "/" + step.at("step").as_string();
        StepCheck check(where);
        g_steps = g_steps + 1;
        const std::vector<uint8_t> envelope = step.at("envelope_hex").as_bytes_from_hex();
        Answer answer;
        rig.gauge->receive(envelope.data(), envelope.size(), step.at("uptime_us").as_uint64(),
                           answer);

        const JsonValue& expect = step.at("expect");
        const std::string& kind = expect.at("answer").as_string();
        if (kind == "plain_command_result") {
            check_plain_answer(check, corpus().at("constants"), expect, answer);
        } else if (kind == "sealed") {
            check_sealed(check, where, rig, expect, answer);
        } else if (kind == "none") {
            check.equal("answered", answer.kind != AnswerKind::NONE, false);
        } else {
            check.fail("unknown expected answer " + kind);
        }
        check_state(check, step.at("state_after"), rig);

        if (step.has("body") && step.has("sealed_with")) {
            crypto::AeadKey key = {};
            if (named_key(step.at("sealed_with").as_string(), key)) {
                check_reseal(check, step, key);
                g_resealed = g_resealed + 1;
            } else {
                g_reseal_skipped = g_reseal_skipped + 1;
            }
        }
    }
}

}  // namespace

OBDUCK_TEST(the_constants_and_detail_codes_are_the_files) {
    const JsonValue& constants = corpus().at("constants");
    e2e_envelope::test_support::check_format_constants(constants);
    StepCheck check("class 11 constants");
    const JsonValue& kinds = constants.at("management_kinds");
    check.equal("MANAGEMENT_CHALLENGE_REQUEST",
                static_cast<uint32_t>(e2e_envelope::KIND_MANAGEMENT_CHALLENGE_REQUEST),
                u32_at(kinds, "MANAGEMENT_CHALLENGE_REQUEST"));
    check.equal("MANAGEMENT_CHALLENGE", static_cast<uint32_t>(e2e_envelope::KIND_MANAGEMENT_CHALLENGE),
                u32_at(kinds, "MANAGEMENT_CHALLENGE"));
    check.equal("MANAGEMENT_REQUEST", static_cast<uint32_t>(e2e_envelope::KIND_MANAGEMENT_REQUEST),
                u32_at(kinds, "MANAGEMENT_REQUEST"));
    check.equal("MANAGEMENT_RESULT", static_cast<uint32_t>(e2e_envelope::KIND_MANAGEMENT_RESULT),
                u32_at(kinds, "MANAGEMENT_RESULT"));
    check.equal<uint64_t>("challenge_lifetime_us", e2e_envelope::CHALLENGE_LIFETIME_US,
                          constants.at("challenge_lifetime_us").as_uint64());
    check.equal<uint32_t>("hub logical address", gauge_management::HUB_LOGICAL_ADDRESS, 0x01);
}

OBDUCK_TEST(the_kdf_gives_the_salt_prk_and_both_keys) {
    const JsonValue& kdf = corpus().at("kdf");
    const JsonValue& inputs = kdf.at("inputs");
    const JsonValue& labels = kdf.at("labels_ascii");
    const JsonValue& expected = kdf.at("expected");
    StepCheck check("kdf");

    check.equal<std::string>("salt label", gauge_management::MANAGEMENT_SALT_LABEL,
                             labels.at("salt").as_string());
    check.equal<std::string>("mgmt_c2d label", gauge_management::MANAGEMENT_C2D_LABEL,
                             labels.at("mgmt_c2d").as_string());
    check.equal<std::string>("mgmt_d2c label", gauge_management::MANAGEMENT_D2C_LABEL,
                             labels.at("mgmt_d2c").as_string());

    e2e_envelope::KeyContext context;
    context.begin(gauge_management::MANAGEMENT_SALT_LABEL, id_from_hex(inputs.at("project_id_hex")),
                  id_from_hex(inputs.at("device_id_hex")),
                  root_from_hex(inputs.at("device_management_root_hex")));
    check.equal<std::string>("salt", hex_from_bytes(context.salt().data(), context.salt().size()),
                             expected.at("salt_hex").as_string());
    check.equal<std::string>("prk", hex_from_bytes(context.prk().data(), context.prk().size()),
                             expected.at("prk_hex").as_string());

    const gauge_management::ManagementKeys keys = derived_keys();
    check.equal<std::string>("mgmt_c2d", hex_from_bytes(keys.console_to_device.data(), 32),
                             expected.at("mgmt_c2d_hex").as_string());
    check.equal<std::string>("mgmt_d2c", hex_from_bytes(keys.device_to_console.data(), 32),
                             expected.at("mgmt_d2c_hex").as_string());
}

OBDUCK_TEST(every_envelope_seals_opens_and_codes_byte_for_byte) {
    const JsonValue& envelopes = corpus().at("envelopes");
    OBDUCK_CHECK_EQ(envelopes.size(), static_cast<std::size_t>(5));
    for (std::size_t index = 0; index < envelopes.size(); index = index + 1) {
        const JsonValue& vector = envelopes.at(index);
        StepCheck check("envelope " + vector.at("name").as_string());
        crypto::AeadKey key = {};
        if (!named_key(vector.at("key").as_string(), key)) {
            check.fail("no key named " + vector.at("key").as_string());
            continue;
        }

        e2e_envelope::Header header;
        header.purpose = static_cast<uint8_t>(u32_at(vector, "purpose"));
        header.direction = static_cast<uint8_t>(u32_at(vector, "direction"));
        header.kind = static_cast<uint8_t>(u32_at(vector, "kind"));
        header.project_id = id_from_hex(vector.at("project_id_hex"));
        header.target_id = id_from_hex(vector.at("target_id_hex"));
        const std::vector<uint8_t> nonce = vector.at("nonce_hex").as_bytes_from_hex();
        std::memcpy(header.nonce.data(), nonce.data(), header.nonce.size());

        const JsonValue& body_vector = vector.at("body");
        const std::vector<uint8_t> body = body_vector.at("body_hex").as_bytes_from_hex();
        uint8_t sealed[e2e_envelope::MAX_ENVELOPE_BYTES] = {};
        const std::size_t length =
            e2e_envelope::seal(key, header, body.data(), body.size(), sealed, sizeof(sealed));
        check.equal("envelope_length", length,
                    static_cast<std::size_t>(vector.at("envelope_length").as_uint64()));
        if (length < e2e_envelope::MIN_ENVELOPE_BYTES) {
            check.fail("did not seal");
            continue;
        }
        check.equal<std::string>("header", hex_from_bytes(sealed, e2e_envelope::HEADER_BYTES),
                                 vector.at("header_hex").as_string());
        check.equal<std::string>("ciphertext",
                                 hex_from_bytes(sealed + e2e_envelope::HEADER_BYTES, body.size()),
                                 vector.at("ciphertext_hex").as_string());
        check.equal<std::string>("tag",
                                 hex_from_bytes(sealed + e2e_envelope::HEADER_BYTES + body.size(),
                                                e2e_envelope::TAG_BYTES),
                                 vector.at("tag_hex").as_string());
        check.equal<std::string>("envelope", hex_from_bytes(sealed, length),
                                 vector.at("envelope_hex").as_string());

        const std::vector<uint8_t> envelope = vector.at("envelope_hex").as_bytes_from_hex();
        uint8_t opened[e2e_envelope::MAX_BODY_BYTES] = {};
        std::size_t opened_length = 0;
        check.equal("opens", e2e_envelope::open(key, envelope.data(), envelope.size(), opened,
                                                opened_length),
                    true);
        check.equal<std::string>("opened body", hex_from_bytes(opened, opened_length),
                                 body_vector.at("body_hex").as_string());
        // The other direction's key opens nothing.
        const gauge_management::ManagementKeys keys = corpus_keys();
        const crypto::AeadKey& other = header.direction == static_cast<uint8_t>(
                                                               e2e_envelope::Direction::CONSOLE_TO_TARGET)
                                           ? keys.device_to_console
                                           : keys.console_to_device;
        check.equal("the other direction's key opens it",
                    e2e_envelope::open(other, envelope.data(), envelope.size(), opened,
                                       opened_length),
                    false);

        const std::string& message = body_vector.at("message").as_string();
        std::vector<std::string> problems;
        compare_body(message, body_vector.at("fields"), body, problems);
        check.fail_all(problems);
        if (header.direction ==
            static_cast<uint8_t>(e2e_envelope::Direction::TARGET_TO_CONSOLE)) {
            std::vector<uint8_t> encoded;
            check.equal("encodes", encode_answer_body(message, body_vector.at("fields"), encoded),
                        true);
            check.equal<std::string>("encoded body", hex_from_bytes(encoded),
                                     body_vector.at("body_hex").as_string());
        }
    }
}

OBDUCK_TEST(every_scenario_step) {
    const JsonValue& scenarios = corpus().at("scenarios");
    OBDUCK_CHECK(scenarios.size() >= 2);
    for (std::size_t index = 0; index < scenarios.size(); index = index + 1) {
        run_scenario(scenarios.at(index));
    }
}

OBDUCK_TEST(every_step_ran_and_every_request_with_a_known_key_resealed) {
    std::size_t steps = 0;
    std::size_t with_body = 0;
    const JsonValue& scenarios = corpus().at("scenarios");
    for (std::size_t index = 0; index < scenarios.size(); index = index + 1) {
        const JsonValue& list = scenarios.at(index).at("steps");
        for (std::size_t step = 0; step < list.size(); step = step + 1) {
            if (list.at(step).at("op").as_string() == "request") {
                steps = steps + 1;
                if (list.at(step).has("body") && list.at(step).has("sealed_with")) {
                    with_body = with_body + 1;
                }
            }
        }
    }
    OBDUCK_CHECK_EQ(g_steps, steps);
    OBDUCK_CHECK_EQ(g_resealed + g_reseal_skipped, with_body);
    // Only key_of_another_device's key is not in the file: it is derived from a root the
    // fixture does not carry.
    OBDUCK_CHECK_EQ(g_reseal_skipped, static_cast<std::size_t>(1));
    std::printf("      class 11: %zu request steps, %zu resealed, %zu under a key the file does "
                "not give\n",
                g_steps, g_resealed, g_reseal_skipped);
}
