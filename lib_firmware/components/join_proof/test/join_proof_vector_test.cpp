// Vector class 16, the V1 join proof, run against the firmware's bodies, verifiers and prover
// (D-097).
//
// docs/14-wire-format.md § "V1 join proof - frozen" takes effect for an endpoint once it passes
// schema/testvectors/join_proof_v1.json. This runner covers the whole file: the join-proof keys
// of both edges, the four bodies byte for byte, every scenario step for A's verifier and B's,
// with each refusal's CommandResult and the state after each step, and C's verdict on each
// answer. The file was generated from the documents with Python's hmac, not from this code.

#include "obduck/join_proof/join_proof.hpp"

#include "obduck/pair_keys/pair_keys.hpp"
#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace jp = obduck::join_proof;
namespace pk = obduck::pair_keys;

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
    static const JsonValue document = load_vector("join_proof_v1.json");
    return document;
}

const JsonValue& fixture() {
    return vector_file().at("fixture");
}

template <std::size_t SIZE>
std::array<uint8_t, SIZE> array_of(const std::string& hex) {
    const Bytes bytes = obduck::vectors::require_bytes_from_hex(hex);
    if (bytes.size() != SIZE) {
        std::fprintf(stderr, "expected %zu bytes, got %zu: %s\n", SIZE, bytes.size(), hex.c_str());
        std::abort();
    }
    std::array<uint8_t, SIZE> out = {};
    std::memcpy(out.data(), bytes.data(), SIZE);
    return out;
}

template <std::size_t SIZE>
std::array<uint8_t, SIZE> fixture_array(const char* key) {
    return array_of<SIZE>(fixture().at(key).as_string());
}

template <std::size_t SIZE>
std::string hex_of(const std::array<uint8_t, SIZE>& value) {
    return hex_from_bytes(value.data(), SIZE);
}

pk::ProjectId project_id() {
    return fixture_array<16>("project_id_hex");
}

pk::DeviceId hub_id() {
    return fixture_array<16>("hub_id_hex");
}

pk::DeviceId gauge_id() {
    return fixture_array<16>("gauge_id_hex");
}

pk::DeviceId bridge_id() {
    return fixture_array<16>("bridge_id_hex");
}

uint32_t join_revision() {
    return static_cast<uint32_t>(fixture().at("join_revision").as_uint64());
}

// C's proof to `verifier`: the fixture's transaction and revision, the verifier's boot nonce.
jp::JoinFields proof_fields(const pk::DeviceId& verifier, const char* boot_nonce_key) {
    jp::JoinFields fields;
    fields.project_id = project_id();
    fields.prover_id = gauge_id();
    fields.verifier_id = verifier;
    fields.transaction_id = fixture_array<16>("transaction_id_hex");
    fields.project_revision = join_revision();
    fields.verifier_boot_nonce = fixture_array<16>(boot_nonce_key);
    return fields;
}

pk::JoinProofKey join_key(const char* root_key, const pk::DeviceId& prover, const pk::DeviceId& verifier) {
    pk::PairContext context;
    const pk::PairRoot root = fixture_array<32>(root_key);
    pk::JoinProofKey key = {};
    if (context.begin(project_id(), prover, verifier, root) != pk::DeriveStatus::OK ||
        pk::derive_join_proof_key(context, prover, verifier, key) != pk::DeriveStatus::OK) {
        std::fprintf(stderr, "join key derivation failed\n");
        std::abort();
    }
    return key;
}

uint64_t status_named(const std::string& name) {
    return vector_file().at("constants").at("status_codes").at(name).as_uint64();
}

uint64_t detail_named(const std::string& name) {
    return vector_file().at("constants").at("detail_codes").at(name).as_uint64();
}

std::string hex_or_null(const JsonValue& value) {
    return value.is_null() ? std::string("null") : value.as_string();
}

}  // namespace

OBDUCK_TEST(the_constants_are_this_codes) {
    const JsonValue& constants = vector_file().at("constants");
    OBDUCK_CHECK_EQ(vector_file().at("wire_format_class").as_uint64(), static_cast<uint64_t>(16));
    const JsonValue& kinds = constants.at("kinds");
    OBDUCK_CHECK_EQ(kinds.at("JOIN_PROOF").as_uint64(), static_cast<uint64_t>(jp::BodyKind::JOIN_PROOF));
    OBDUCK_CHECK_EQ(kinds.at("JOIN_ACCEPTED").as_uint64(), static_cast<uint64_t>(jp::BodyKind::JOIN_ACCEPTED));
    OBDUCK_CHECK_EQ(kinds.at("PEER_CONFIRMED").as_uint64(), static_cast<uint64_t>(jp::BodyKind::PEER_CONFIRMED));
    OBDUCK_CHECK_EQ(constants.at("version").as_uint64(), static_cast<uint64_t>(jp::VERSION));
    const JsonValue& lengths = constants.at("lengths");
    OBDUCK_CHECK_EQ(lengths.at("JOIN_PROOF").as_uint64(), static_cast<uint64_t>(jp::JOIN_PROOF_BYTES));
    OBDUCK_CHECK_EQ(lengths.at("JOIN_ACCEPTED").as_uint64(), static_cast<uint64_t>(jp::JOIN_ACCEPTED_BYTES));
    OBDUCK_CHECK_EQ(lengths.at("PEER_CONFIRMED").as_uint64(), static_cast<uint64_t>(jp::PEER_CONFIRMED_BYTES));
    OBDUCK_CHECK_EQ(constants.at("tag_bytes").as_uint64(), static_cast<uint64_t>(jp::TAG_BYTES));
    OBDUCK_CHECK_EQ(std::string(jp::TAG_LABEL), constants.at("tag_label_ascii").as_string());

    OBDUCK_CHECK_EQ(status_named("OK"), static_cast<uint64_t>(obduck_ctl_StatusCode_STATUS_CODE_OK));
    OBDUCK_CHECK_EQ(status_named("INVALID_ARGUMENT"),
                    static_cast<uint64_t>(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT));
    OBDUCK_CHECK_EQ(status_named("UNSUPPORTED"), static_cast<uint64_t>(obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED));
    OBDUCK_CHECK_EQ(status_named("WRONG_STATE"), static_cast<uint64_t>(obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE));
    OBDUCK_CHECK_EQ(status_named("PERMISSION_DENIED"),
                    static_cast<uint64_t>(obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED));
    OBDUCK_CHECK_EQ(status_named("UNSUPPORTED_MAJOR"),
                    static_cast<uint64_t>(obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED_MAJOR));

    OBDUCK_CHECK_EQ(detail_named("NONE"), static_cast<uint64_t>(jp::JoinDetail::NONE));
    OBDUCK_CHECK_EQ(detail_named("MALFORMED_PAYLOAD"), static_cast<uint64_t>(jp::JoinDetail::MALFORMED_PAYLOAD));
    OBDUCK_CHECK_EQ(detail_named("WRONG_TARGET"), static_cast<uint64_t>(jp::JoinDetail::WRONG_TARGET));
    OBDUCK_CHECK_EQ(detail_named("TRANSACTION_MISMATCH"),
                    static_cast<uint64_t>(jp::JoinDetail::TRANSACTION_MISMATCH));
    OBDUCK_CHECK_EQ(detail_named("INVALID_IDENTIFIER"), static_cast<uint64_t>(jp::JoinDetail::INVALID_IDENTIFIER));
    OBDUCK_CHECK_EQ(detail_named("JOIN_PROOF_INVALID"), static_cast<uint64_t>(jp::JoinDetail::JOIN_PROOF_INVALID));
}

OBDUCK_TEST(the_join_keys_of_both_edges_come_from_the_frozen_kdf) {
    const JsonValue& keys = vector_file().at("keys");
    OBDUCK_CHECK_EQ(hex_of(join_key("a_to_c_root_hex", gauge_id(), hub_id())), keys.at("join_c_to_a_hex").as_string());
    OBDUCK_CHECK_EQ(hex_of(join_key("a_to_c_root_hex", hub_id(), gauge_id())), keys.at("join_a_to_c_hex").as_string());
    OBDUCK_CHECK_EQ(hex_of(join_key("b_to_c_root_hex", gauge_id(), bridge_id())), keys.at("join_c_to_b_hex").as_string());
    OBDUCK_CHECK_EQ(hex_of(join_key("b_to_c_root_hex", bridge_id(), gauge_id())), keys.at("join_b_to_c_hex").as_string());
}

OBDUCK_TEST(every_body_encodes_and_reads_back_byte_for_byte) {
    const JsonValue& bodies = vector_file().at("bodies");
    OBDUCK_CHECK_EQ(bodies.size(), static_cast<std::size_t>(4));
    const jp::JoinFields to_a = proof_fields(hub_id(), "hub_boot_nonce_hex");
    const jp::JoinFields to_b = proof_fields(bridge_id(), "bridge_boot_nonce_hex");
    const pk::JoinProofKey c_to_a = array_of<32>(vector_file().at("keys").at("join_c_to_a_hex").as_string());
    const pk::JoinProofKey a_to_c = array_of<32>(vector_file().at("keys").at("join_a_to_c_hex").as_string());
    const pk::JoinProofKey c_to_b = array_of<32>(vector_file().at("keys").at("join_c_to_b_hex").as_string());
    const pk::JoinProofKey b_to_c = array_of<32>(vector_file().at("keys").at("join_b_to_c_hex").as_string());

    uint8_t proof_to_a[jp::MAX_BODY_BYTES] = {};
    uint8_t proof_to_b[jp::MAX_BODY_BYTES] = {};
    OBDUCK_CHECK_EQ(jp::encode_join_proof(c_to_a, to_a, proof_to_a, sizeof(proof_to_a)), jp::JOIN_PROOF_BYTES);
    OBDUCK_CHECK_EQ(jp::encode_join_proof(c_to_b, to_b, proof_to_b, sizeof(proof_to_b)), jp::JOIN_PROOF_BYTES);

    for (std::size_t index = 0; index < bodies.size(); ++index) {
        const JsonValue& entry = bodies.at(index);
        const std::string name = "bodies " + entry.at("name").as_string();
        uint8_t body[jp::MAX_BODY_BYTES] = {};
        std::size_t length = 0;
        const pk::JoinProofKey* key = nullptr;
        if (name == "bodies join_proof_to_a") {
            std::memcpy(body, proof_to_a, jp::JOIN_PROOF_BYTES);
            length = jp::JOIN_PROOF_BYTES;
            key = &c_to_a;
        } else if (name == "bodies join_proof_to_b") {
            std::memcpy(body, proof_to_b, jp::JOIN_PROOF_BYTES);
            length = jp::JOIN_PROOF_BYTES;
            key = &c_to_b;
        } else if (name == "bodies join_accepted") {
            jp::AcceptedFields accepted;
            accepted.active_revision = join_revision();
            accepted.dictionary_sha256 = fixture_array<32>("dictionary_sha256_hex");
            accepted.broadcast_key = fixture_array<32>("broadcast_key_hex");
            length = jp::encode_join_accepted(a_to_c, proof_to_a + jp::ECHO_OFFSET, accepted, body, sizeof(body));
            key = &a_to_c;
        } else if (name == "bodies peer_confirmed") {
            length = jp::encode_peer_confirmed(b_to_c, proof_to_b + jp::ECHO_OFFSET, body, sizeof(body));
            key = &b_to_c;
        }
        OBDUCK_CHECK(key != nullptr);
        CHECK_EQ_IN(name, entry.at("key").as_string() + "_hex", std::string(key == &c_to_a   ? "join_c_to_a_hex"
                                                                            : key == &a_to_c ? "join_a_to_c_hex"
                                                                            : key == &c_to_b ? "join_c_to_b_hex"
                                                                                             : "join_b_to_c_hex"));
        CHECK_EQ_IN(name, static_cast<uint64_t>(length), entry.at("length").as_uint64());
        CHECK_EQ_IN(name, hex_from_bytes(body, length - jp::TAG_BYTES), entry.at("unsigned_hex").as_string());
        CHECK_EQ_IN(name, hex_from_bytes(body + length - jp::TAG_BYTES, jp::TAG_BYTES), entry.at("tag_hex").as_string());
        CHECK_EQ_IN(name, hex_from_bytes(body, length), entry.at("body_hex").as_string());

        const Bytes vector_body = entry.at("body_hex").as_bytes_from_hex();
        CHECK_EQ_IN(name, jp::tag_verifies(*key, vector_body.data(), vector_body.size()), true);
        jp::JoinFields fields;
        jp::read_fields(vector_body.data(), fields);
        const jp::JoinFields& expected = (fields.verifier_id == hub_id()) ? to_a : to_b;
        CHECK_EQ_IN(name, hex_of(fields.project_id), hex_of(expected.project_id));
        CHECK_EQ_IN(name, hex_of(fields.prover_id), hex_of(expected.prover_id));
        CHECK_EQ_IN(name, hex_of(fields.transaction_id), hex_of(expected.transaction_id));
        CHECK_EQ_IN(name, fields.project_revision, expected.project_revision);
        CHECK_EQ_IN(name, hex_of(fields.verifier_boot_nonce), hex_of(expected.verifier_boot_nonce));
    }
}

namespace {

std::unique_ptr<jp::JoinVerifier> verifier_from(const JsonValue& scenario) {
    const JsonValue& initial = scenario.at("initial");
    const std::string role = scenario.at("verifier").as_string();
    const pk::DeviceId own = array_of<16>(scenario.at("verifier_id_hex").as_string());
    const jp::BootNonce boot = array_of<16>(initial.at("boot_nonce_hex").as_string());
    std::unique_ptr<jp::JoinVerifier> verifier;
    if (role == "hub") {
        verifier.reset(new jp::JoinVerifier(project_id(), own, boot,
                                            static_cast<uint32_t>(initial.at("active_revision").as_uint64()),
                                            fixture_array<32>("dictionary_sha256_hex"),
                                            fixture_array<32>("broadcast_key_hex")));
    } else {
        verifier.reset(new jp::JoinVerifier(project_id(), own, boot));
    }
    const JsonValue& pending = initial.at("pending");
    const bool added = verifier->add_member(jp::MemberState::PENDING, array_of<16>(pending.at("device_id_hex").as_string()),
                                            array_of<16>(pending.at("transaction_id_hex").as_string()),
                                            static_cast<uint32_t>(pending.at("next_revision").as_uint64()),
                                            array_of<32>(pending.at("pair_root_hex").as_string()));
    if (!added) {
        std::fprintf(stderr, "the scenario's pending member was not added\n");
        std::abort();
    }
    return verifier;
}

}  // namespace

OBDUCK_TEST(every_scenario_step_runs_through_its_verifier) {
    const JsonValue& scenarios = vector_file().at("scenarios");
    OBDUCK_CHECK_EQ(scenarios.size(), static_cast<std::size_t>(3));
    std::size_t hub_scenarios = 0;
    std::size_t bridge_scenarios = 0;
    for (std::size_t index = 0; index < scenarios.size(); ++index) {
        const JsonValue& scenario = scenarios.at(index);
        const std::string name = scenario.at("name").as_string();
        const bool hub = scenario.at("verifier").as_string() == "hub";
        hub_scenarios += hub ? 1 : 0;
        bridge_scenarios += hub ? 0 : 1;
        std::unique_ptr<jp::JoinVerifier> verifier = verifier_from(scenario);
        CHECK_EQ_IN(name, static_cast<int>(verifier->role()),
                    static_cast<int>(hub ? jp::VerifierRole::HUB : jp::VerifierRole::BRIDGE));
        const pk::DeviceId member = array_of<16>(scenario.at("initial").at("pending").at("device_id_hex").as_string());

        const JsonValue& steps = scenario.at("steps");
        for (std::size_t at = 0; at < steps.size(); ++at) {
            const JsonValue& step = steps.at(at);
            const std::string op = step.at("op").as_string();
            const std::string context =
                "scenario " + name + " step " + (step.has("step") ? step.at("step").as_string() : op);
            if (op == "reboot") {
                CHECK_EQ_IN(context, verifier->reboot(array_of<16>(step.at("boot_nonce_hex").as_string())), true);
            } else {
                CHECK_EQ_IN(context, op, std::string("proof"));
                const Bytes body = step.at("body_hex").as_bytes_from_hex();
                uint8_t answer[jp::MAX_BODY_BYTES] = {};
                const jp::VerifierOutcome outcome =
                    verifier->handle(array_of<16>(step.at("authenticated_peer_hex").as_string()), body.data(),
                                     body.size(), answer, sizeof(answer));
                const JsonValue& expect = step.at("expect");
                const std::string kind = expect.at("answer").as_string();
                if (kind == "command_result") {
                    CHECK_EQ_IN(context, static_cast<int>(outcome.answer),
                                static_cast<int>(jp::VerifierOutcome::Answer::COMMAND_RESULT));
                    CHECK_EQ_IN(context, outcome.body_length, static_cast<std::size_t>(0));
                    CHECK_EQ_IN(context, outcome.promoted, false);
                    obduck_ctl_CommandResult result;
                    jp::fill_command_result(outcome, result);
                    const JsonValue& expected = expect.at("result");
                    CHECK_EQ_IN(context, static_cast<uint64_t>(result.request_id), expected.at("request_id").as_uint64());
                    CHECK_EQ_IN(context, static_cast<uint64_t>(result.status), expected.at("status").as_uint64());
                    CHECK_EQ_IN(context, static_cast<uint64_t>(result.detail_code), expected.at("detail_code").as_uint64());
                    CHECK_EQ_IN(context, static_cast<uint64_t>(result.state_revision),
                                expected.at("state_revision").as_uint64());
                    CHECK_EQ_IN(context, static_cast<uint64_t>(result.status), status_named(expect.at("status").as_string()));
                    CHECK_EQ_IN(context, static_cast<uint64_t>(result.detail_code),
                                detail_named(expect.at("detail").as_string()));
                } else {
                    const jp::VerifierOutcome::Answer wanted = kind == "JOIN_ACCEPTED"
                                                                   ? jp::VerifierOutcome::Answer::JOIN_ACCEPTED
                                                                   : jp::VerifierOutcome::Answer::PEER_CONFIRMED;
                    CHECK_EQ_IN(context, kind == "JOIN_ACCEPTED" || kind == "PEER_CONFIRMED", true);
                    CHECK_EQ_IN(context, static_cast<int>(outcome.answer), static_cast<int>(wanted));
                    CHECK_EQ_IN(context, static_cast<uint64_t>(outcome.status), status_named("OK"));
                    CHECK_EQ_IN(context, hex_from_bytes(answer, outcome.body_length), expect.at("body_hex").as_string());
                }
            }

            const JsonValue& after = step.at("state_after");
            jp::TransactionId transaction = {};
            const jp::MemberState state = verifier->member_state(member, &transaction);
            const std::string pending = state == jp::MemberState::PENDING ? hex_of(transaction) : std::string("null");
            const std::string active = state == jp::MemberState::ACTIVE ? hex_of(transaction) : std::string("null");
            CHECK_EQ_IN(context + " (pending)", pending, hex_or_null(after.at("pending")));
            CHECK_EQ_IN(context + " (active_member)", active, hex_or_null(after.at("active_member")));
            if (after.at("active_revision").is_null()) {
                // B has no project revision of its own to report.
                CHECK_EQ_IN(context, hub, false);
            } else {
                CHECK_EQ_IN(context + " (active_revision)", static_cast<uint64_t>(verifier->active_revision()),
                            after.at("active_revision").as_uint64());
            }
        }
    }
    OBDUCK_CHECK_EQ(hub_scenarios, static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(bridge_scenarios, static_cast<std::size_t>(1));
}

OBDUCK_TEST(a_promotion_is_reported_once_for_the_caller_to_persist) {
    const JsonValue& scenario = vector_file().at("scenarios").at(0);
    std::unique_ptr<jp::JoinVerifier> verifier = verifier_from(scenario);
    const JsonValue& steps = scenario.at("steps");
    std::size_t promotions = 0;
    for (std::size_t at = 0; at < steps.size(); ++at) {
        const JsonValue& step = steps.at(at);
        if (step.at("op").as_string() != "proof" || step.at("expect").at("answer").as_string() == "command_result") {
            continue;
        }
        const Bytes body = step.at("body_hex").as_bytes_from_hex();
        uint8_t answer[jp::MAX_BODY_BYTES] = {};
        const jp::VerifierOutcome outcome =
            verifier->handle(gauge_id(), body.data(), body.size(), answer, sizeof(answer));
        promotions += outcome.promoted ? 1 : 0;
        if (step.at("step").as_string() == "valid_proof_again") {
            break;
        }
    }
    OBDUCK_CHECK_EQ(promotions, static_cast<std::size_t>(1));
}

OBDUCK_TEST(bs_verifier_has_no_reboot_rule_to_apply) {
    const JsonValue& scenario = vector_file().at("scenarios").at(2);
    OBDUCK_CHECK_EQ(scenario.at("verifier").as_string(), std::string("bridge"));
    std::unique_ptr<jp::JoinVerifier> verifier = verifier_from(scenario);
    OBDUCK_CHECK(!verifier->reboot(fixture_array<16>("hub_boot_nonce_hex")));
    OBDUCK_CHECK(verifier->member_state(gauge_id(), nullptr) == jp::MemberState::PENDING);
}

OBDUCK_TEST(c_gives_every_answer_the_vectors_verdict) {
    const JsonValue& prover = vector_file().at("prover");
    const jp::DictionarySha256 own_dictionary = array_of<32>(prover.at("own_dictionary_sha256_hex").as_string());

    jp::JoinProver to_a;
    OBDUCK_CHECK(to_a.begin(jp::VerifierRole::HUB, proof_fields(hub_id(), "hub_boot_nonce_hex"),
                            fixture_array<32>("a_to_c_root_hex"), &own_dictionary));
    OBDUCK_CHECK_EQ(hex_from_bytes(to_a.proof(), to_a.proof_length()), prover.at("proof_sent").as_string());
    jp::JoinProver to_b;
    OBDUCK_CHECK(to_b.begin(jp::VerifierRole::BRIDGE, proof_fields(bridge_id(), "bridge_boot_nonce_hex"),
                            fixture_array<32>("b_to_c_root_hex"), nullptr));
    OBDUCK_CHECK_EQ(hex_from_bytes(to_b.proof(), to_b.proof_length()),
                    vector_file().at("bodies").at(2).at("body_hex").as_string());

    const JsonValue& cases = prover.at("cases");
    OBDUCK_CHECK_EQ(cases.size(), static_cast<std::size_t>(10));
    for (std::size_t index = 0; index < cases.size(); ++index) {
        const JsonValue& entry = cases.at(index);
        const std::string name = "prover " + entry.at("name").as_string();
        const bool from_bridge = entry.has("from") && entry.at("from").as_string() == "bridge";
        const Bytes answer = entry.at("body_hex").as_bytes_from_hex();
        jp::BroadcastKey key = {};
        const jp::ProverVerdict verdict = (from_bridge ? to_b : to_a).judge(answer.data(), answer.size(), key);
        CHECK_EQ_IN(name, std::string(jp::prover_verdict_name(verdict)), entry.at("verdict").as_string());
        // C stores broadcast_key only on an accepted JOIN_ACCEPTED, and it is the one A sent.
        const std::string expected_key = (verdict == jp::ProverVerdict::ACCEPT && !from_bridge)
                                             ? hex_from_bytes(answer.data() + 124, 32)
                                             : std::string(64, '0');
        CHECK_EQ_IN(name, hex_of(key), expected_key);
    }
}
