// Wire-format class 9, command authority and boot identity, run against the Hub's real
// dispatchers (docs/17-mvp-usb-protocol.md § Step 7 — commands; D-082, D-083).
//
// Every step of schema/testvectors/command_authority_v1.json runs as its how_to_run block says.
// A local_usb step is an ExecuteCommand record, framed and fed byte by byte into usb_protocol's
// real Dispatcher, whose executor is the Hub's real HubCommands driving the real RT publisher on
// link_loopback. A radio step is the payload as the body of a non-critical CtlEnvelope through
// ctl_dispatch's real CtlDispatcher, from an authenticated peer whose device ID is the fixture's
// Gauge, answered from the Hub's production hub_runtime::RadioStatus. The two share the
// scenario's one boot_identity::CommandTarget, which every boot begins again
// (hub_command_rig.hpp).
//
// The expectations are the corpus's, written from the documents; nothing here restates one. Each
// response is compared field by field, human_detail excepted, and the Hub's streaming flag,
// logging flag and state revision are checked after every step. A one_of step is the replay when
// its bytes are the record's and the execution otherwise, and a scenario's at_least_executed
// counts the executions. Every mismatch is reported with its scenario and step and the run goes
// on, so one defect shows every step it reaches.

#include "hub_command_rig.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include "control.pb.h"
#include "pb_decode.h"

#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace obduck;
using obduck::hub_runtime::test_support::command_envelope;
using obduck::hub_runtime::test_support::complete_hello;
using obduck::hub_runtime::test_support::deliver_radio;
using obduck::hub_runtime::test_support::Dictionary;
using obduck::hub_runtime::test_support::HubRig;
using obduck::hub_runtime::test_support::RadioOutcome;
using obduck::hub_runtime::test_support::read_usb_reply;
using obduck::hub_runtime::test_support::UsbReply;
using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

namespace {

constexpr uint8_t GAUGE_ADDRESS = 0x20;

constexpr uint32_t COMMAND_RESULT = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_COMMAND_RESULT;
constexpr uint32_t STATUS_REPORT = obduck_ctl_CtlMessageType_CTL_MESSAGE_TYPE_STATUS_REPORT;

uint32_t u32_at(const JsonValue& object, const char* key) {
    return static_cast<uint32_t>(object.at(key).as_uint64());
}

bool present(const JsonValue& object, const char* key) {
    return object.has(key) && !object.at(key).is_null();
}

// Reports every mismatch of one step, naming it, without stopping the run.
class StepCheck {
public:
    explicit StepCheck(const std::string& where) : where_(where) {}

    void fail(const std::string& what) {
        test::report_failure(__FILE__, __LINE__, where_ + ": " + what);
    }

    template <typename Value>
    void equal(const std::string& field, const Value& actual, const Value& expected) {
        if (!(actual == expected)) {
            fail(field + " is " + test::describe_value(actual) + ", expected " +
                 test::describe_value(expected));
        }
    }

private:
    std::string where_;
};

// The report fields the corpus fixes, wherever the report came from.
struct ReportFields {
    std::vector<uint8_t> boot_nonce;
    uint32_t project_revision = 0;
    uint32_t state_revision = 0;
    bool streaming = false;
    bool logging = false;
};

void check_report(StepCheck& check, const JsonValue& expected, const ReportFields& actual) {
    bool compared = false;
    if (expected.has("boot_nonce")) {
        check.equal<std::string>("report.boot_nonce", hex_from_bytes(actual.boot_nonce),
                                 expected.at("boot_nonce").as_string());
        compared = true;
    }
    if (expected.has("project_revision")) {
        check.equal("report.project_revision", actual.project_revision,
                    u32_at(expected, "project_revision"));
        compared = true;
    }
    if (expected.has("state_revision")) {
        check.equal("report.state_revision", actual.state_revision,
                    u32_at(expected, "state_revision"));
        compared = true;
    }
    if (expected.has("streaming")) {
        check.equal("report.streaming", actual.streaming, expected.at("streaming").as_boolean());
        compared = true;
    }
    if (expected.has("logging")) {
        check.equal("report.logging", actual.logging, expected.at("logging").as_boolean());
        compared = true;
    }
    if (!compared) {
        check.fail("the corpus lists no report field this runner knows");
    }
}

void check_result(StepCheck& check, const JsonValue& expected, uint32_t request_id,
                  uint32_t status, uint32_t detail_code, uint32_t state_revision) {
    check.equal("result.request_id", request_id, u32_at(expected, "request_id"));
    check.equal("result.status", status, u32_at(expected, "status"));
    check.equal("result.detail_code", detail_code, u32_at(expected, "detail_code"));
    check.equal("result.state_revision", state_revision, u32_at(expected, "state_revision"));
}

// The Hub's streaming flag, logging flag and state revision.
void check_state(StepCheck& check, const JsonValue& expected, const HubRig& hub) {
    const bool streaming = expected.at("streaming").as_boolean();
    check.equal("streaming", hub.streaming(), streaming);
    check.equal("streaming requested", hub.streaming_requested(), streaming);
    check.equal("logging", hub.logging(), expected.at("logging").as_boolean());
    check.equal("state revision", hub.state_revision(), u32_at(expected, "state_revision"));
}

// The answer to one local_usb step: the reply record as sent, empty when there was none.
std::vector<uint8_t> send_usb_request(StepCheck& check, HubRig& hub, const JsonValue& step) {
    const std::string& peer_name = step.at("peer").as_string();
    usb_protocol::PeerRole role = usb_protocol::PeerRole::UNKNOWN;
    if (peer_name == "console") {
        role = usb_protocol::PeerRole::CONSOLE;
    } else if (peer_name == "gauge") {
        role = usb_protocol::PeerRole::GAUGE;
    } else {
        check.fail("unknown peer " + peer_name);
        return std::vector<uint8_t>();
    }
    return hub_runtime::test_support::ask_usb(
        hub.usb(), static_cast<uint16_t>(usb_protocol::MessageType::EXECUTE_COMMAND),
        u32_at(step, "header_request_id"), step.at("payload_hex").as_bytes_from_hex(), role);
}

// `answer` against one answer the corpus allows, field by field.
void check_usb_answer(StepCheck& check, const JsonValue& step, const JsonValue& expect,
                      const std::vector<uint8_t>& answer) {
    const uint32_t header_request_id = u32_at(step, "header_request_id");
    UsbReply reply;
    if (answer.empty() || !read_usb_reply(answer, reply)) {
        check.fail("no reply record");
        return;
    }
    check.equal("reply message type", static_cast<uint32_t>(reply.header.message_type),
                static_cast<uint32_t>(usb_protocol::MessageType::EXECUTE_COMMAND));
    check.equal("reply flags", static_cast<uint32_t>(reply.header.flags),
                static_cast<uint32_t>(usb_protocol::FLAG_RESPONSE));
    check.equal("reply request ID", reply.header.request_id, header_request_id);

    usb_protocol::ExecuteCommandResponse response;
    if (!usb_protocol::decode_execute_command_response(reply.payload.data(), reply.payload.size(),
                                                       response)) {
        check.fail("the reply is not an ExecuteCommandResponse: " + hex_from_bytes(reply.payload));
        return;
    }
    check.equal("status", response.status.status, u32_at(expect, "status"));
    check.equal("detail_code", response.status.detail_code, u32_at(expect, "detail_code"));

    if (present(expect, "result")) {
        if (!response.has_result) {
            check.fail("no CommandResult, expected one");
        } else {
            check_result(check, expect.at("result"), response.result.request_id,
                         response.result.status, response.result.detail_code,
                         response.result.state_revision);
        }
    } else if (response.has_result) {
        check.fail("a CommandResult, expected the preamble alone");
    }

    if (present(expect, "report")) {
        if (!response.has_report) {
            check.fail("no StatusReport, expected one");
        } else {
            ReportFields fields;
            fields.boot_nonce.assign(response.report.boot_nonce.data(),
                                     response.report.boot_nonce.data() +
                                         response.report.boot_nonce.length());
            fields.project_revision = response.report.project_revision;
            fields.state_revision = response.report.state_revision;
            fields.streaming = response.report.streaming;
            fields.logging = response.report.logging;
            check_report(check, expect.at("report"), fields);
        }
    } else if (response.has_report) {
        check.fail("a StatusReport, expected none");
    }
}

void run_radio_request(StepCheck& check, HubRig& hub, const radio_session::Peer& gauge,
                       const JsonValue& step, std::vector<uint8_t>& answer_out) {
    if (step.at("peer").as_string() != "gauge") {
        check.fail("a radio step from " + step.at("peer").as_string());
        return;
    }
    const JsonValue& expect = step.at("expect");
    const std::vector<uint8_t> message =
        command_envelope(step.at("payload_hex").as_bytes_from_hex(), false);
    std::vector<uint8_t> buffer(ctl_transport::MAX_MESSAGE_BYTES, 0);
    const RadioOutcome outcome =
        deliver_radio(hub.radio(), gauge, message, false, buffer.data(), buffer.size());
    if (!outcome.responded) {
        check.fail(outcome.refused
                       ? "the stream closed with code " + std::to_string(outcome.close_code)
                       : std::string("no answer"));
        return;
    }
    answer_out.assign(buffer.data(), buffer.data() + outcome.length);

    std::unique_ptr<obduck_ctl_CtlEnvelope> envelope(new obduck_ctl_CtlEnvelope);
    *envelope = obduck_ctl_CtlEnvelope_init_zero;
    pb_istream_t stream = pb_istream_from_buffer(answer_out.data(), answer_out.size());
    if (!pb_decode(&stream, obduck_ctl_CtlEnvelope_fields, envelope.get())) {
        check.fail("the answer is not a CtlEnvelope");
        return;
    }
    check.equal("answer critical", envelope->critical, false);
    pb_istream_t body = pb_istream_from_buffer(envelope->body.bytes, envelope->body.size);

    const std::string& kind = expect.at("reply").as_string();
    if (kind == "status_report") {
        check.equal("answer msg_type", envelope->msg_type, STATUS_REPORT);
        obduck_ctl_StatusReport report = obduck_ctl_StatusReport_init_zero;
        if (envelope->msg_type != STATUS_REPORT ||
            !pb_decode(&body, obduck_ctl_StatusReport_fields, &report)) {
            check.fail("no StatusReport");
            return;
        }
        ReportFields fields;
        fields.boot_nonce.assign(report.boot_nonce.bytes,
                                 report.boot_nonce.bytes + report.boot_nonce.size);
        fields.project_revision = report.project_revision;
        fields.state_revision = report.state_revision;
        fields.streaming = report.streaming;
        fields.logging = report.logging;
        check_report(check, expect.at("report"), fields);
    } else if (kind == "command_result") {
        check.equal("answer msg_type", envelope->msg_type, COMMAND_RESULT);
        obduck_ctl_CommandResult result = obduck_ctl_CommandResult_init_zero;
        if (envelope->msg_type != COMMAND_RESULT ||
            !pb_decode(&body, obduck_ctl_CommandResult_fields, &result)) {
            check.fail("no CommandResult");
            return;
        }
        check.equal("status", static_cast<uint32_t>(result.status), u32_at(expect, "status"));
        check.equal("detail_code", result.detail_code, u32_at(expect, "detail_code"));
        check_result(check, expect.at("result"), result.request_id,
                     static_cast<uint32_t>(result.status), result.detail_code,
                     result.state_revision);
    } else {
        check.fail("unknown reply kind " + kind);
    }
}

}  // namespace

OBDUCK_TEST(the_fixture_is_the_hub_this_build_runs) {
    // The cache-miss scenario counts on a cache of this many entries, and the plan scenarios name
    // the dictionary's topic: both only mean what they say against this build.
    const JsonValue corpus = load_vector("command_authority_v1.json");
    const JsonValue& fixture = corpus.at("fixture");
    const Dictionary dictionary;
    OBDUCK_CHECK(dictionary.read);
    OBDUCK_CHECK_EQ(static_cast<std::size_t>(fixture.at("result_cache_entries").as_uint64()),
                    boot_identity::RESULT_CACHE_ENTRIES);
    OBDUCK_CHECK_EQ(u32_at(fixture, "active_plan_id"),
                    static_cast<uint32_t>(dictionary.layout.topic_id));
    OBDUCK_CHECK_EQ(fixture.at("gauge_device_id").as_bytes_from_hex().size(),
                    pair_keys::DEVICE_ID_BYTES);
}

OBDUCK_TEST(every_class_9_step_is_answered_as_the_documents_say) {
    const JsonValue corpus = load_vector("command_authority_v1.json");
    const JsonValue& fixture = corpus.at("fixture");
    const JsonValue& scenarios = corpus.at("scenarios");
    OBDUCK_CHECK(scenarios.size() > 0);
    const Dictionary dictionary;
    OBDUCK_CHECK(dictionary.read);
    const uint32_t project_revision = u32_at(fixture, "active_project_revision");
    const uint32_t boot_state_revision = u32_at(fixture, "boot_state_revision");

    radio_session::Peer gauge;
    gauge.in_use = true;
    gauge.logical_address = GAUGE_ADDRESS;
    const std::vector<uint8_t> gauge_id = fixture.at("gauge_device_id").as_bytes_from_hex();
    OBDUCK_CHECK_EQ(gauge_id.size(), gauge.device_id.size());
    std::memcpy(gauge.device_id.data(), gauge_id.data(), gauge.device_id.size());

    std::size_t requests = 0;
    std::size_t requests_compared = 0;
    for (std::size_t scenario_index = 0; scenario_index < scenarios.size();
         scenario_index = scenario_index + 1) {
        const JsonValue& scenario = scenarios.at(scenario_index);
        const std::string& scenario_name = scenario.at("name").as_string();
        const JsonValue& steps = scenario.at("steps");

        // "Each scenario starts from a fresh target." Every boot begins this one again.
        boot_identity::CommandTarget target;
        std::unique_ptr<HubRig> hub;
        std::map<std::string, std::vector<uint8_t>> answers;
        std::set<std::string> executed;

        for (std::size_t step_index = 0; step_index < steps.size(); step_index = step_index + 1) {
            const JsonValue& step = steps.at(step_index);
            const std::string& op = step.at("op").as_string();
            const std::string name = step.has("name") ? step.at("name").as_string() : op;
            StepCheck check(scenario_name + " / " + std::to_string(step_index) + " " + name);

            if (op == "boot") {
                // A reboot ends the USB connection and everything in RAM but the target.
                hub.reset();
                std::vector<uint8_t> nonce;
                const bool drawn = !step.at("boot").is_null();
                if (drawn) {
                    nonce = fixture.at("boot_nonces")
                                .at(step.at("boot").as_string())
                                .as_bytes_from_hex();
                    if (nonce.size() != boot_identity::BOOT_NONCE_BYTES) {
                        check.fail("the fixture's nonce is not 16 bytes");
                        continue;
                    }
                }
                hub.reset(new HubRig(target, dictionary, project_revision, boot_state_revision,
                                     drawn ? nonce.data() : nullptr));
                if (!hub->ready()) {
                    check.fail("the Hub did not boot as the fixture says");
                }
                check_state(check, step.at("state"), *hub);
                continue;
            }
            if (hub == nullptr) {
                check.fail("a step before the first boot");
                continue;
            }
            if (op == "hello") {
                if (!complete_hello(hub->usb())) {
                    check.fail("Hello was not answered OK");
                }
                continue;
            }
            if (op == "reconnect") {
                hub->usb().connection_reset();
                continue;
            }
            if (op != "request") {
                check.fail("unknown op " + op);
                continue;
            }

            requests = requests + 1;
            if (answers.count(name) != 0) {
                check.fail("a second step of this name");
            }
            const std::string& origin = step.at("origin").as_string();
            const JsonValue* chosen = &step.at("expect");
            std::vector<uint8_t> answer;
            if (origin == "local_usb") {
                answer = send_usb_request(check, *hub, step);
                if (chosen->has("one_of")) {
                    // Replayed when it is the record's bytes, else executed: the corpus makes
                    // the two differ, so the bytes say which answer this was.
                    const JsonValue& replayed = chosen->at("one_of").at(0);
                    const std::string& earlier = replayed.at("same_response_as").as_string();
                    const bool replay = answers.count(earlier) != 0 && answers[earlier] == answer;
                    chosen = &chosen->at("one_of").at(replay ? 0 : 1);
                    if (!replay) {
                        executed.insert(name);
                    }
                }
                check_usb_answer(check, step, *chosen, answer);
            } else if (origin == "radio") {
                run_radio_request(check, *hub, gauge, step, answer);
            } else {
                check.fail("unknown origin " + origin);
                continue;
            }
            requests_compared = requests_compared + 1;

            const JsonValue& expect = *chosen;
            if (present(expect, "same_response_as")) {
                const std::string& earlier = expect.at("same_response_as").as_string();
                if (answers.count(earlier) == 0) {
                    check.fail("no earlier step " + earlier);
                } else if (answers[earlier] != answer) {
                    check.fail("the response is not " + earlier + "'s byte for byte: " +
                               hex_from_bytes(answer) + " against " +
                               hex_from_bytes(answers[earlier]));
                }
            }
            answers[name] = answer;
            check_state(check, step.at("expect").at("state_after"), *hub);
        }

        // A cache that never evicts answers every one_of step from its records.
        if (scenario.has("at_least_executed")) {
            const JsonValue& bound = scenario.at("at_least_executed");
            const JsonValue& named = bound.at("steps");
            std::size_t count = 0;
            for (std::size_t index = 0; index < named.size(); index = index + 1) {
                count = count + executed.count(named.at(index).as_string());
            }
            StepCheck check(scenario_name + " / at_least_executed");
            if (count < bound.at("count").as_uint64()) {
                check.fail(std::to_string(count) + " of " + std::to_string(named.size()) +
                           " were executed, expected at least " +
                           std::to_string(bound.at("count").as_uint64()));
            }
        }
    }

    OBDUCK_CHECK(requests > 0);
    OBDUCK_CHECK_EQ(requests_compared, requests);
}
