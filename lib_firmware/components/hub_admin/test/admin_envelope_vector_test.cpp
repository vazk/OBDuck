// Wire-format class 10, the Console <-> Hub roster and runtime envelopes, run against the Hub's
// HubAdmin (docs/14-wire-format.md section "V1 end-to-end envelopes - frozen"; D-097, D-098).
//
// Every case of schema/testvectors/admin_envelope_v1.json runs as its how_to_run block says:
//
//   kdf        derive_admin_keys from the inputs gives the salt, the PRK and the four keys.
//   envelopes  each byte-exact envelope seals from its body to header_hex, ciphertext_hex, tag_hex
//              and envelope_hex, and opens back to body_hex. A Console -> Hub body decodes to its
//              fields; a Hub -> Console body encodes from its fields to body_hex.
//   scenarios  each boot step boots the Hub, and each request step delivers envelope_hex at its
//              uptime. The answer is compared with `expect`: nothing, a plain CommandResult, or
//              a sealed envelope of the expected kind under the purpose's hub -> Console key, whose
//              body is compared field by field (every schema field, listed or default) and
//              whose status and detail match their names. Then the Hub's state against
//              state_after. A step with a body is resealed from it and must give envelope_hex.
//
// Challenge IDs are drawn as the file fixes them; answer nonces are the runner's own and are
// not compared. The runtime domain is a model of the fixture: streaming on at the boot state
// revision, one plan, and a state revision that moves only when streaming changes (D-064).
// Every mismatch is reported with its scenario and step, and the run goes on.

#include "envelope_vector_support.hpp"

#include "obduck/e2e_envelope/keys.hpp"
#include "obduck/hub_admin/hub_admin.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include "admin.pb.h"
#include "control.pb.h"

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
using obduck::e2e_envelope::test_support::compare_command_result;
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
    static const JsonValue document = load_vector("admin_envelope_v1.json");
    return document;
}

// The keys the Hub is given: derived from the kdf inputs, as the firmware derives them.
hub_admin::AdminKeys derived_keys() {
    const JsonValue& inputs = corpus().at("kdf").at("inputs");
    hub_admin::AdminKeys keys;
    hub_admin::derive_admin_keys(root_from_hex(inputs.at("project_admin_key_hex")),
                                 id_from_hex(inputs.at("project_id_hex")),
                                 id_from_hex(inputs.at("hub_id_hex")), keys);
    return keys;
}

// The keys the runner seals and opens with: the file's, so a derivation defect shows in every
// scenario and not only in the KDF case.
hub_admin::AdminKeys corpus_keys() {
    const JsonValue& expected = corpus().at("kdf").at("expected");
    hub_admin::AdminKeys keys;
    keys.roster_c2h = key_from_hex(expected.at("roster_c2h_hex"));
    keys.roster_h2c = key_from_hex(expected.at("roster_h2c_hex"));
    keys.runtime_c2h = key_from_hex(expected.at("runtime_c2h_hex"));
    keys.runtime_h2c = key_from_hex(expected.at("runtime_h2c_hex"));
    return keys;
}

// The key a vector names, or false for one the runner cannot know.
bool named_key(const std::string& name, crypto::AeadKey& key_out) {
    const hub_admin::AdminKeys keys = corpus_keys();
    if (name == "roster_c2h") {
        key_out = keys.roster_c2h;
    } else if (name == "roster_h2c") {
        key_out = keys.roster_h2c;
    } else if (name == "runtime_c2h") {
        key_out = keys.runtime_c2h;
    } else if (name == "runtime_h2c") {
        key_out = keys.runtime_h2c;
    } else if (name == "bridge_key") {
        key_out = key_from_hex(corpus().at("fixture").at("bridge_key_hex"));
    } else {
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// Field comparison, one function per message, every schema field
// ---------------------------------------------------------------------------------------------

void compare_stage_member(const JsonValue& expected, const obduck_admin_StageMember& actual,
                          const std::string& prefix, std::vector<std::string>& problems) {
    FieldMatcher match(expected, prefix, problems);
    match.bytes("device_id", actual.device_id.size, actual.device_id.bytes);
    match.bytes("factory_mac", actual.factory_mac.size, actual.factory_mac.bytes);
    match.number("role", static_cast<uint64_t>(actual.role));
    match.bytes("pair_root", actual.pair_root.size, actual.pair_root.bytes);
    match.number("logical_address", actual.logical_address);
    match.bytes("configuration_sha256", actual.configuration_sha256.size,
                actual.configuration_sha256.bytes);
    match.finish();
}

void compare_roster_request(const JsonValue& expected, const obduck_admin_RosterRequest& actual,
                            std::vector<std::string>& problems) {
    FieldMatcher match(expected, "", problems);
    match.bytes("challenge_id", actual.challenge_id.size, actual.challenge_id.bytes);
    match.bytes("boot_nonce", actual.boot_nonce.size, actual.boot_nonce.bytes);
    match.number("current_revision", actual.current_revision);
    match.number("next_revision", actual.next_revision);
    match.bytes("transaction_id", actual.transaction_id.size, actual.transaction_id.bytes);
    match.number("expires_uptime_us", actual.expires_uptime_us);
    if (match.message("stage_member",
                      actual.which_op == obduck_admin_RosterRequest_stage_member_tag)) {
        compare_stage_member(match.sub("stage_member"), actual.op.stage_member,
                             match.sub_prefix("stage_member"), problems);
    }
    if (match.message("abort_transaction",
                      actual.which_op == obduck_admin_RosterRequest_abort_transaction_tag)) {
        FieldMatcher empty(match.sub("abort_transaction"), match.sub_prefix("abort_transaction"),
                           problems);
        empty.finish();
    }
    match.finish();
}

void compare_challenge(const JsonValue& expected, const obduck_admin_AdminChallenge& actual,
                       std::vector<std::string>& problems) {
    FieldMatcher match(expected, "", problems);
    match.bytes("challenge_id", actual.challenge_id.size, actual.challenge_id.bytes);
    match.bytes("boot_nonce", actual.boot_nonce.size, actual.boot_nonce.bytes);
    match.number("project_revision", actual.project_revision);
    match.number("uptime_us", actual.uptime_us);
    match.number("expires_uptime_us", actual.expires_uptime_us);
    match.finish();
}

void compare_roster_result(const JsonValue& expected, const obduck_admin_RosterResult& actual,
                           std::vector<std::string>& problems) {
    FieldMatcher match(expected, "", problems);
    match.bytes("challenge_id", actual.challenge_id.size, actual.challenge_id.bytes);
    match.bytes("transaction_id", actual.transaction_id.size, actual.transaction_id.bytes);
    match.number("status", static_cast<uint64_t>(actual.status));
    match.number("detail_code", actual.detail_code);
    match.number("project_revision", actual.project_revision);
    match.number("pending_revision", actual.pending_revision);
    match.boolean("already_applied", actual.already_applied);
    match.finish();
}

void compare_command_request(const JsonValue& expected, const obduck_ctl_CommandRequest& actual,
                             const std::string& prefix, std::vector<std::string>& problems) {
    FieldMatcher match(expected, prefix, problems);
    match.bytes("sender_id", actual.sender_id.size, actual.sender_id.bytes);
    match.number("request_id", actual.request_id);
    match.number("project_revision", actual.project_revision);
    match.bytes("boot_nonce", actual.boot_nonce.size, actual.boot_nonce.bytes);
    if (match.message("get_status",
                      actual.which_command == obduck_ctl_CommandRequest_get_status_tag)) {
        FieldMatcher empty(match.sub("get_status"), match.sub_prefix("get_status"), problems);
        empty.finish();
    }
    if (match.message("set_streaming",
                      actual.which_command == obduck_ctl_CommandRequest_set_streaming_tag)) {
        FieldMatcher inner(match.sub("set_streaming"), match.sub_prefix("set_streaming"),
                           problems);
        inner.boolean("enabled", actual.command.set_streaming.enabled);
        inner.finish();
    }
    if (match.message("select_telemetry_plan",
                      actual.which_command == obduck_ctl_CommandRequest_select_telemetry_plan_tag)) {
        FieldMatcher inner(match.sub("select_telemetry_plan"),
                           match.sub_prefix("select_telemetry_plan"), problems);
        inner.number("plan_id", actual.command.select_telemetry_plan.plan_id);
        inner.finish();
    }
    const bool other_command =
        actual.which_command != 0 &&
        actual.which_command != obduck_ctl_CommandRequest_get_status_tag &&
        actual.which_command != obduck_ctl_CommandRequest_set_streaming_tag &&
        actual.which_command != obduck_ctl_CommandRequest_select_telemetry_plan_tag;
    if (other_command) {
        problems.push_back(prefix + "a command no vector of this class carries is set");
    }
    match.finish();
}

void compare_runtime_command(const JsonValue& expected, const obduck_admin_RuntimeCommand& actual,
                             std::vector<std::string>& problems) {
    FieldMatcher match(expected, "", problems);
    match.number("deadline_uptime_us", actual.deadline_uptime_us);
    match.number("expected_state_revision", actual.expected_state_revision);
    if (match.message("request", actual.has_request)) {
        compare_command_request(match.sub("request"), actual.request, "request.", problems);
    }
    match.finish();
}

void compare_status_report(const JsonValue& expected, const obduck_ctl_StatusReport& actual,
                           const std::string& prefix, std::vector<std::string>& problems) {
    FieldMatcher match(expected, prefix, problems);
    match.bytes("project_id", actual.project_id.size, actual.project_id.bytes);
    match.bytes("hub_device_id", actual.hub_device_id.size, actual.hub_device_id.bytes);
    match.number("project_revision", actual.project_revision);
    match.number("state_revision", actual.state_revision);
    match.bytes("boot_nonce", actual.boot_nonce.size, actual.boot_nonce.bytes);
    match.number("can_mode", static_cast<uint64_t>(actual.can_mode));
    match.boolean("streaming", actual.streaming);
    match.boolean("logging", actual.logging);
    match.boolean("storage_fault", actual.storage_fault);
    match.boolean("configuration_fault", actual.configuration_fault);
    match.bytes("dictionary_sha256", actual.dictionary_sha256.size, actual.dictionary_sha256.bytes);
    match.number("last_error", actual.last_error);
    if (actual.fw_version[0] != '\0') {
        problems.push_back(prefix + "fw_version is set; no vector of this class lists it");
    }
    match.number("uptime_us", actual.uptime_us);
    match.finish();
}

void compare_runtime_result(const JsonValue& expected, const obduck_admin_RuntimeResult& actual,
                            std::vector<std::string>& problems) {
    FieldMatcher match(expected, "", problems);
    if (match.message("result", actual.has_result)) {
        compare_command_result(match.sub("result"), actual.result, "result.", problems);
    }
    if (match.message("status", actual.has_status)) {
        compare_status_report(match.sub("status"), actual.status, "status.", problems);
    }
    match.finish();
}

// ---------------------------------------------------------------------------------------------
// Building the Hub -> Console bodies from their fields, as the Hub encodes them
// ---------------------------------------------------------------------------------------------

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

bool bool_or_false(const JsonValue& object, const char* name) {
    return object.has(name) && object.at(name).as_boolean();
}

obduck_admin_AdminChallenge challenge_from(const JsonValue& fields) {
    obduck_admin_AdminChallenge message = obduck_admin_AdminChallenge_init_zero;
    put_bytes(message.challenge_id, fields, "challenge_id");
    put_bytes(message.boot_nonce, fields, "boot_nonce");
    message.project_revision = static_cast<uint32_t>(number_or_zero(fields, "project_revision"));
    message.uptime_us = number_or_zero(fields, "uptime_us");
    message.expires_uptime_us = number_or_zero(fields, "expires_uptime_us");
    return message;
}

obduck_admin_RosterResult roster_result_from(const JsonValue& fields) {
    obduck_admin_RosterResult message = obduck_admin_RosterResult_init_zero;
    put_bytes(message.challenge_id, fields, "challenge_id");
    put_bytes(message.transaction_id, fields, "transaction_id");
    message.status = static_cast<obduck_ctl_StatusCode>(number_or_zero(fields, "status"));
    message.detail_code = static_cast<uint32_t>(number_or_zero(fields, "detail_code"));
    message.project_revision = static_cast<uint32_t>(number_or_zero(fields, "project_revision"));
    message.pending_revision = static_cast<uint32_t>(number_or_zero(fields, "pending_revision"));
    message.already_applied = bool_or_false(fields, "already_applied");
    return message;
}

obduck_admin_RuntimeResult runtime_result_from(const JsonValue& fields) {
    obduck_admin_RuntimeResult message = obduck_admin_RuntimeResult_init_zero;
    if (fields.has("result")) {
        const JsonValue& result = fields.at("result");
        message.has_result = true;
        message.result.request_id = static_cast<uint32_t>(number_or_zero(result, "request_id"));
        message.result.status = static_cast<obduck_ctl_StatusCode>(number_or_zero(result, "status"));
        message.result.detail_code = static_cast<uint32_t>(number_or_zero(result, "detail_code"));
        message.result.state_revision =
            static_cast<uint32_t>(number_or_zero(result, "state_revision"));
    }
    if (fields.has("status")) {
        const JsonValue& report = fields.at("status");
        message.has_status = true;
        put_bytes(message.status.project_id, report, "project_id");
        put_bytes(message.status.hub_device_id, report, "hub_device_id");
        message.status.project_revision =
            static_cast<uint32_t>(number_or_zero(report, "project_revision"));
        message.status.state_revision =
            static_cast<uint32_t>(number_or_zero(report, "state_revision"));
        put_bytes(message.status.boot_nonce, report, "boot_nonce");
        message.status.streaming = bool_or_false(report, "streaming");
        message.status.logging = bool_or_false(report, "logging");
        put_bytes(message.status.dictionary_sha256, report, "dictionary_sha256");
        message.status.uptime_us = number_or_zero(report, "uptime_us");
    }
    return message;
}

// One decoded body, against its fields, by the message the vector names.
void compare_body(const std::string& message, const JsonValue& fields,
                  const std::vector<uint8_t>& body, std::vector<std::string>& problems) {
    if (message == "obduck.admin.AdminChallengeRequest") {
        obduck_admin_AdminChallengeRequest decoded = obduck_admin_AdminChallengeRequest_init_zero;
        if (!e2e_envelope::decode_body(obduck_admin_AdminChallengeRequest_fields, body.data(),
                                       body.size(), &decoded)) {
            problems.push_back("the body does not decode");
        }
        FieldMatcher empty(fields, "", problems);
        empty.finish();
    } else if (message == "obduck.admin.AdminChallenge") {
        obduck_admin_AdminChallenge decoded = obduck_admin_AdminChallenge_init_zero;
        if (!e2e_envelope::decode_body(obduck_admin_AdminChallenge_fields, body.data(),
                                       body.size(), &decoded)) {
            problems.push_back("the body does not decode");
            return;
        }
        compare_challenge(fields, decoded, problems);
    } else if (message == "obduck.admin.RosterRequest") {
        obduck_admin_RosterRequest decoded = obduck_admin_RosterRequest_init_zero;
        if (!e2e_envelope::decode_body(obduck_admin_RosterRequest_fields, body.data(),
                                       body.size(), &decoded)) {
            problems.push_back("the body does not decode");
            return;
        }
        compare_roster_request(fields, decoded, problems);
    } else if (message == "obduck.admin.RosterResult") {
        obduck_admin_RosterResult decoded = obduck_admin_RosterResult_init_zero;
        if (!e2e_envelope::decode_body(obduck_admin_RosterResult_fields, body.data(),
                                       body.size(), &decoded)) {
            problems.push_back("the body does not decode");
            return;
        }
        compare_roster_result(fields, decoded, problems);
    } else if (message == "obduck.admin.RuntimeCommand") {
        obduck_admin_RuntimeCommand decoded = obduck_admin_RuntimeCommand_init_zero;
        if (!e2e_envelope::decode_body(obduck_admin_RuntimeCommand_fields, body.data(),
                                       body.size(), &decoded)) {
            problems.push_back("the body does not decode");
            return;
        }
        compare_runtime_command(fields, decoded, problems);
    } else if (message == "obduck.admin.RuntimeResult") {
        obduck_admin_RuntimeResult decoded = obduck_admin_RuntimeResult_init_zero;
        if (!e2e_envelope::decode_body(obduck_admin_RuntimeResult_fields, body.data(),
                                       body.size(), &decoded)) {
            problems.push_back("the body does not decode");
            return;
        }
        compare_runtime_result(fields, decoded, problems);
    } else {
        problems.push_back("no comparator for " + message);
    }
}

// The Hub -> Console bodies, encoded from their fields as HubAdmin encodes them. Empty `out`
// with false for a message the Hub does not send.
bool encode_answer_body(const std::string& message, const JsonValue& fields,
                        std::vector<uint8_t>& out) {
    uint8_t buffer[e2e_envelope::MAX_BODY_BYTES] = {};
    std::size_t length = 0;
    bool ok = false;
    if (message == "obduck.admin.AdminChallenge") {
        const obduck_admin_AdminChallenge body = challenge_from(fields);
        ok = e2e_envelope::encode_body(obduck_admin_AdminChallenge_fields, &body, buffer,
                                       sizeof(buffer), length);
    } else if (message == "obduck.admin.RosterResult") {
        const obduck_admin_RosterResult body = roster_result_from(fields);
        ok = e2e_envelope::encode_body(obduck_admin_RosterResult_fields, &body, buffer,
                                       sizeof(buffer), length);
    } else if (message == "obduck.admin.RuntimeResult") {
        const obduck_admin_RuntimeResult body = runtime_result_from(fields);
        ok = e2e_envelope::encode_body(obduck_admin_RuntimeResult_fields, &body, buffer,
                                       sizeof(buffer), length);
    }
    out.assign(buffer, buffer + length);
    return ok;
}

// ---------------------------------------------------------------------------------------------
// The Hub's runtime, as the fixture describes it
// ---------------------------------------------------------------------------------------------

class RuntimeModel : public hub_admin::RuntimeDomain {
public:
    RuntimeModel() {
        const JsonValue& fixture = corpus().at("fixture");
        boot_state_revision_ = u32_at(fixture, "boot_state_revision");
        boot_streaming_ = fixture.at("boot_streaming").as_boolean();
        plan_id_ = u32_at(fixture, "active_plan_id");
        dictionary_ = fixture.at("dictionary_sha256_hex").as_bytes_from_hex();
        boot();
    }

    // Streaming is boot-scoped (D-049); the state revision starts where the fixture says.
    void boot() {
        streaming_ = boot_streaming_;
        state_revision_ = boot_state_revision_;
    }

    bool streaming() const {
        return streaming_;
    }

    uint32_t state_revision() const override {
        return state_revision_;
    }

    void fill_status(obduck_ctl_StatusReport& report) override {
        report.streaming = streaming_;
        report.logging = false;
        report.dictionary_sha256.size = static_cast<pb_size_t>(dictionary_.size());
        std::memcpy(report.dictionary_sha256.bytes, dictionary_.data(), dictionary_.size());
    }

    hub_admin::RuntimeOutcome execute(const obduck_ctl_CommandRequest& request) override {
        hub_admin::RuntimeOutcome outcome;
        switch (request.which_command) {
            case obduck_ctl_CommandRequest_set_streaming_tag:
                // A desired state, never a toggle: the revision moves only when it changes.
                if (request.command.set_streaming.enabled != streaming_) {
                    streaming_ = request.command.set_streaming.enabled;
                    state_revision_ = state_revision_ + 1;
                }
                return outcome;
            case obduck_ctl_CommandRequest_select_telemetry_plan_tag:
                if (request.command.select_telemetry_plan.plan_id != plan_id_) {
                    outcome.status = obduck_ctl_StatusCode_STATUS_CODE_NOT_FOUND;
                }
                return outcome;
            default:
                // No scenario of this class logs (D-095).
                outcome.status = obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED;
                outcome.detail_code = 4;
                return outcome;
        }
    }

private:
    uint32_t boot_state_revision_ = 0;
    bool boot_streaming_ = false;
    uint32_t plan_id_ = 0;
    std::vector<uint8_t> dictionary_;
    bool streaming_ = false;
    uint32_t state_revision_ = 0;
};

// One scenario's Hub: a fresh HubAdmin over the fixture's roster, its model and its draws.
struct HubUnderTest {
    HubUnderTest()
        : challenge_ids(corpus().at("fixture").at("challenge_tag").as_string()),
          keys(corpus_keys()),
          project_id(id_from_hex(corpus().at("fixture").at("project_id_hex"))),
          hub_id(id_from_hex(corpus().at("fixture").at("hub_id_hex"))),
          hub(new hub_admin::HubAdmin(project_id, hub_id, derived_keys(), runtime, nonces,
                                      challenge_ids)) {
        const JsonValue& fixture = corpus().at("fixture");
        const JsonValue& roster = fixture.at("roster");
        std::vector<hub_admin::RosterMember> members;
        for (std::size_t index = 0; index < roster.size(); index = index + 1) {
            const JsonValue& entry = roster.at(index);
            hub_admin::RosterMember member;
            member.device_id = id_from_hex(entry.at("device_id_hex"));
            const std::vector<uint8_t> mac = entry.at("factory_mac_hex").as_bytes_from_hex();
            std::memcpy(member.factory_mac.data(), mac.data(), member.factory_mac.size());
            member.logical_address = u32_at(entry, "logical_address");
            members.push_back(member);
        }
        hub->set_roster(u32_at(fixture, "active_project_revision"), members.data(),
                        members.size());
    }

    RuntimeModel runtime;
    NonceDraws nonces;
    ChallengeDraws challenge_ids;
    // The file's keys, which open the Hub's answers.
    hub_admin::AdminKeys keys;
    Id project_id;
    Id hub_id;
    std::unique_ptr<hub_admin::HubAdmin> hub;
};

// One allowed answer, as a list of problems: empty when the answer is this one.
std::vector<std::string> answer_problems(HubUnderTest& rig, const std::string& where,
                                         const JsonValue& expect, uint8_t purpose,
                                         const Answer& answer) {
    std::vector<std::string> problems;
    const std::string& kind = expect.at("answer").as_string();
    if (kind == "none") {
        if (answer.kind != AnswerKind::NONE) {
            problems.push_back("an answer was sent, expected none");
        }
        return problems;
    }
    if (kind == "plain_command_result") {
        if (answer.kind != AnswerKind::PLAIN_RESULT) {
            problems.push_back("expected a plain CommandResult");
            return problems;
        }
        obduck_ctl_CommandResult result = obduck_ctl_CommandResult_init_zero;
        if (!e2e_envelope::decode_body(obduck_ctl_CommandResult_fields, answer.bytes,
                                       answer.length, &result)) {
            problems.push_back("the plain answer is not a CommandResult");
            return problems;
        }
        compare_command_result(expect.at("result"), result, "result.", problems);
        return problems;
    }
    if (kind != "sealed") {
        problems.push_back("unknown expected answer " + kind);
        return problems;
    }
    if (answer.kind != AnswerKind::SEALED) {
        problems.push_back(answer.kind == AnswerKind::NONE ? "no answer, expected a sealed one"
                                                           : "a plain answer, expected a sealed one");
        return problems;
    }
    const bool roster = purpose == static_cast<uint8_t>(e2e_envelope::Purpose::ROSTER);
    const crypto::AeadKey& answer_key = roster ? rig.keys.roster_h2c : rig.keys.runtime_h2c;
    const crypto::AeadKey& request_key = roster ? rig.keys.roster_c2h : rig.keys.runtime_c2h;
    const uint8_t expected_kind = static_cast<uint8_t>(u32_at(expect, "kind"));
    std::vector<uint8_t> body;
    StepCheck envelope_check(where + ": sealed answer");
    if (!open_sealed_answer(envelope_check, answer, purpose, expected_kind, rig.project_id,
                            rig.hub_id, answer_key, request_key, body)) {
        problems.push_back("the sealed answer's envelope is wrong (reported above)");
        return problems;
    }
    std::string message;
    if (roster && expected_kind == e2e_envelope::KIND_ADMIN_CHALLENGE) {
        message = "obduck.admin.AdminChallenge";
    } else if (roster && expected_kind == e2e_envelope::KIND_ROSTER_RESULT) {
        message = "obduck.admin.RosterResult";
    } else if (!roster && expected_kind == e2e_envelope::KIND_RUNTIME_RESULT) {
        message = "obduck.admin.RuntimeResult";
    }
    compare_body(message, expect.at("body"), body, problems);

    // The named status and detail are the numbers in the body.
    if (expect.has("status")) {
        const JsonValue& constants = corpus().at("constants");
        const uint32_t status = u32_at(constants.at("status_codes"), expect.at("status").as_string().c_str());
        const uint32_t detail = u32_at(constants.at("detail_codes"), expect.at("detail").as_string().c_str());
        const JsonValue& fields = roster ? expect.at("body") : expect.at("body").at("result");
        if (u32_at(fields, "status") != status || u32_at(fields, "detail_code") != detail) {
            problems.push_back("the vector's status and detail names disagree with its body");
        }
    }
    return problems;
}

void check_state(StepCheck& check, const JsonValue& expected, HubUnderTest& rig) {
    check.equal("active_revision", rig.hub->active_revision(), u32_at(expected, "active_revision"));
    const hub_admin::PendingRecord& pending = rig.hub->pending();
    const JsonValue& expected_pending = expected.at("pending");
    if (expected_pending.is_null()) {
        check.equal("pending record present", pending.present, false);
    } else {
        check.equal("pending record present", pending.present, true);
        check.equal<std::string>("pending transaction_id",
                                 hex_from_bytes(pending.transaction_id.data(), 16),
                                 expected_pending.at("transaction_id").as_string());
        check.equal("pending next_revision", pending.next_revision,
                    u32_at(expected_pending, "next_revision"));
    }
    check.equal("streaming", rig.runtime.streaming(), expected.at("streaming").as_boolean());
    check.equal("state_revision", rig.runtime.state_revision(), u32_at(expected, "state_revision"));
}

std::size_t g_resealed = 0;
std::size_t g_steps = 0;

void run_scenario(const JsonValue& scenario) {
    HubUnderTest rig;
    const std::string name = scenario.at("name").as_string();
    const JsonValue& steps = scenario.at("steps");
    for (std::size_t index = 0; index < steps.size(); index = index + 1) {
        const JsonValue& step = steps.at(index);
        const std::string& op = step.at("op").as_string();
        if (op == "boot") {
            const std::vector<uint8_t> nonce = step.at("boot_nonce_hex").as_bytes_from_hex();
            e2e_envelope::BootNonce boot_nonce = {};
            std::memcpy(boot_nonce.data(), nonce.data(), boot_nonce.size());
            StepCheck check(name + " step " + test::describe_value(index) + " (boot)");
            check.equal("boot accepted", rig.hub->boot(boot_nonce), true);
            rig.runtime.boot();
            continue;
        }
        const std::string where = name + "/" + step.at("step").as_string();
        StepCheck check(where);
        g_steps = g_steps + 1;
        const std::vector<uint8_t> envelope = step.at("envelope_hex").as_bytes_from_hex();
        Answer answer;
        rig.hub->receive(envelope.data(), envelope.size(), step.at("uptime_us").as_uint64(),
                         answer);
        const uint8_t purpose = envelope.size() > 3 ? envelope[3] : 0;

        const JsonValue& expect = step.at("expect");
        if (expect.has("one_of")) {
            const JsonValue& options = expect.at("one_of");
            std::vector<std::string> all;
            bool matched = false;
            for (std::size_t option = 0; option < options.size(); option = option + 1) {
                const std::vector<std::string> problems =
                    answer_problems(rig, where, options.at(option), purpose, answer);
                if (problems.empty()) {
                    matched = true;
                    break;
                }
                for (const std::string& problem : problems) {
                    all.push_back("option " + test::describe_value(option) + ": " + problem);
                }
            }
            if (!matched) {
                check.fail("the answer is none of the allowed ones");
                check.fail_all(all);
            }
        } else if (expect.at("answer").as_string() == "plain_command_result") {
            check_plain_answer(check, corpus().at("constants"), expect, answer);
        } else {
            check.fail_all(answer_problems(rig, where, expect, purpose, answer));
        }
        check_state(check, step.at("state_after"), rig);

        if (step.has("body") && step.has("sealed_with")) {
            crypto::AeadKey key = {};
            if (named_key(step.at("sealed_with").as_string(), key)) {
                check_reseal(check, step, key);
                g_resealed = g_resealed + 1;
            } else {
                check.fail("the runner has no key named " + step.at("sealed_with").as_string());
            }
        }
    }
}

}  // namespace

OBDUCK_TEST(the_constants_and_detail_codes_are_the_files) {
    e2e_envelope::test_support::check_format_constants(corpus().at("constants"));
    const JsonValue& constants = corpus().at("constants");
    StepCheck check("class 10 constants");
    check.equal("roster ADMIN_CHALLENGE_REQUEST",
                static_cast<uint32_t>(e2e_envelope::KIND_ADMIN_CHALLENGE_REQUEST),
                u32_at(constants.at("roster_kinds"), "ADMIN_CHALLENGE_REQUEST"));
    check.equal("roster ADMIN_CHALLENGE", static_cast<uint32_t>(e2e_envelope::KIND_ADMIN_CHALLENGE),
                u32_at(constants.at("roster_kinds"), "ADMIN_CHALLENGE"));
    check.equal("roster ROSTER_REQUEST", static_cast<uint32_t>(e2e_envelope::KIND_ROSTER_REQUEST),
                u32_at(constants.at("roster_kinds"), "ROSTER_REQUEST"));
    check.equal("roster ROSTER_RESULT", static_cast<uint32_t>(e2e_envelope::KIND_ROSTER_RESULT),
                u32_at(constants.at("roster_kinds"), "ROSTER_RESULT"));
    check.equal("runtime RUNTIME_COMMAND", static_cast<uint32_t>(e2e_envelope::KIND_RUNTIME_COMMAND),
                u32_at(constants.at("runtime_kinds"), "RUNTIME_COMMAND"));
    check.equal("runtime RUNTIME_RESULT", static_cast<uint32_t>(e2e_envelope::KIND_RUNTIME_RESULT),
                u32_at(constants.at("runtime_kinds"), "RUNTIME_RESULT"));
    check.equal<uint64_t>("challenge_lifetime_us", e2e_envelope::CHALLENGE_LIFETIME_US,
                          constants.at("challenge_lifetime_us").as_uint64());
    check.equal<uint64_t>("max_outstanding_challenges", e2e_envelope::MAX_OUTSTANDING_CHALLENGES,
                          constants.at("max_outstanding_challenges").as_uint64());
    check.equal<uint64_t>("challenges_per_second", e2e_envelope::CHALLENGES_PER_SECOND,
                          constants.at("challenges_per_second").as_uint64());
    check.equal<uint64_t>("roster_expiry_max_us", hub_admin::ROSTER_EXPIRY_MAX_US,
                          constants.at("roster_expiry_max_us").as_uint64());
    check.equal<uint64_t>("runtime_deadline_max_us", hub_admin::RUNTIME_DEADLINE_MAX_US,
                          constants.at("runtime_deadline_max_us").as_uint64());
    check.equal<uint64_t>("result_cache_entries", boot_identity::RESULT_CACHE_ENTRIES,
                          corpus().at("fixture").at("result_cache_entries").as_uint64());
}

OBDUCK_TEST(the_kdf_gives_the_salt_prk_and_four_keys) {
    const JsonValue& kdf = corpus().at("kdf");
    const JsonValue& inputs = kdf.at("inputs");
    const JsonValue& labels = kdf.at("labels_ascii");
    const JsonValue& expected = kdf.at("expected");
    StepCheck check("kdf");

    check.equal<std::string>("salt label", hub_admin::ADMIN_SALT_LABEL,
                             labels.at("salt").as_string());
    check.equal<std::string>("roster_c2h label", hub_admin::ROSTER_C2H_LABEL,
                             labels.at("roster_c2h").as_string());
    check.equal<std::string>("roster_h2c label", hub_admin::ROSTER_H2C_LABEL,
                             labels.at("roster_h2c").as_string());
    check.equal<std::string>("runtime_c2h label", hub_admin::RUNTIME_C2H_LABEL,
                             labels.at("runtime_c2h").as_string());
    check.equal<std::string>("runtime_h2c label", hub_admin::RUNTIME_H2C_LABEL,
                             labels.at("runtime_h2c").as_string());

    e2e_envelope::KeyContext context;
    context.begin(hub_admin::ADMIN_SALT_LABEL, id_from_hex(inputs.at("project_id_hex")),
                  id_from_hex(inputs.at("hub_id_hex")),
                  root_from_hex(inputs.at("project_admin_key_hex")));
    check.equal<std::string>("salt", hex_from_bytes(context.salt().data(), context.salt().size()),
                             expected.at("salt_hex").as_string());
    check.equal<std::string>("prk", hex_from_bytes(context.prk().data(), context.prk().size()),
                             expected.at("prk_hex").as_string());

    hub_admin::AdminKeys keys;
    check.equal("derived", hub_admin::derive_admin_keys(
                               root_from_hex(inputs.at("project_admin_key_hex")),
                               id_from_hex(inputs.at("project_id_hex")),
                               id_from_hex(inputs.at("hub_id_hex")), keys),
                true);
    check.equal<std::string>("roster_c2h", hex_from_bytes(keys.roster_c2h.data(), 32),
                             expected.at("roster_c2h_hex").as_string());
    check.equal<std::string>("roster_h2c", hex_from_bytes(keys.roster_h2c.data(), 32),
                             expected.at("roster_h2c_hex").as_string());
    check.equal<std::string>("runtime_c2h", hex_from_bytes(keys.runtime_c2h.data(), 32),
                             expected.at("runtime_c2h_hex").as_string());
    check.equal<std::string>("runtime_h2c", hex_from_bytes(keys.runtime_h2c.data(), 32),
                             expected.at("runtime_h2c_hex").as_string());
}

OBDUCK_TEST(every_envelope_seals_opens_and_codes_byte_for_byte) {
    const JsonValue& envelopes = corpus().at("envelopes");
    OBDUCK_CHECK_EQ(envelopes.size(), static_cast<std::size_t>(7));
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

        // The other three keys open nothing: one key per purpose and direction.
        const hub_admin::AdminKeys keys = corpus_keys();
        const crypto::AeadKey* others[] = {&keys.roster_c2h, &keys.roster_h2c, &keys.runtime_c2h,
                                           &keys.runtime_h2c};
        std::size_t opening = 0;
        for (const crypto::AeadKey* other : others) {
            if (e2e_envelope::open(*other, envelope.data(), envelope.size(), opened,
                                   opened_length)) {
                opening = opening + 1;
            }
        }
        check.equal("keys that open it", opening, static_cast<std::size_t>(1));

        // The firmware decodes what the Console sends and encodes what the Hub answers.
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

OBDUCK_TEST(every_roster_scenario_step) {
    const JsonValue& scenarios = corpus().at("roster_scenarios");
    OBDUCK_CHECK(scenarios.size() >= 5);
    for (std::size_t index = 0; index < scenarios.size(); index = index + 1) {
        run_scenario(scenarios.at(index));
    }
}

OBDUCK_TEST(every_runtime_scenario_step) {
    const JsonValue& scenarios = corpus().at("runtime_scenarios");
    OBDUCK_CHECK(scenarios.size() >= 3);
    for (std::size_t index = 0; index < scenarios.size(); index = index + 1) {
        run_scenario(scenarios.at(index));
    }
}

OBDUCK_TEST(every_step_ran_and_every_request_resealed) {
    // Counts what the two scenario tests above covered, so a corpus that silently loses steps
    // shows here. Runs after them: tests run in the order they are registered.
    std::size_t steps = 0;
    std::size_t with_body = 0;
    const char* groups[] = {"roster_scenarios", "runtime_scenarios"};
    for (const char* group : groups) {
        const JsonValue& scenarios = corpus().at(group);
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
    }
    OBDUCK_CHECK_EQ(g_steps, steps);
    OBDUCK_CHECK_EQ(g_resealed, with_body);
    std::printf("      class 10: %zu request steps, %zu resealed\n", g_steps, g_resealed);
}
