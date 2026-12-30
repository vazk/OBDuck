#pragma once

// What the class 10 and class 11 runners share (hub_admin's admin_envelope_vector_test and
// gauge_management's management_envelope_vector_test): reporting a mismatch without stopping,
// comparing a decoded message with a vector's `fields` object, the deterministic draws the
// vector files fix, and the checks on an answer's envelope. Host-test support only.
//
// FIELD COMPARISON. A vector lists a message's fields by name. Every field the schema has is
// compared: one the vector lists must equal it, and one it does not list must be the default.
// A listed name the comparator does not know is itself a mismatch, so a field cannot be
// skipped by being misspelled or new.

#include "obduck/crypto/crypto.hpp"
#include "obduck/e2e_envelope/envelope.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"

#include "obduck_test.hpp"

#include "control.pb.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace obduck {
namespace e2e_envelope {
namespace test_support {

using vectors::hex_from_bytes;
using vectors::JsonValue;

inline uint32_t u32_at(const JsonValue& object, const char* key) {
    return static_cast<uint32_t>(object.at(key).as_uint64());
}

inline Id id_from_hex(const JsonValue& value) {
    const std::vector<uint8_t> bytes = value.as_bytes_from_hex();
    Id id = {};
    if (bytes.size() == id.size()) {
        std::memcpy(id.data(), bytes.data(), id.size());
    }
    return id;
}

inline RootKey root_from_hex(const JsonValue& value) {
    const std::vector<uint8_t> bytes = value.as_bytes_from_hex();
    RootKey root = {};
    if (bytes.size() == root.size()) {
        std::memcpy(root.data(), bytes.data(), root.size());
    }
    return root;
}

inline crypto::AeadKey key_from_hex(const JsonValue& value) {
    const std::vector<uint8_t> bytes = value.as_bytes_from_hex();
    crypto::AeadKey key = {};
    if (bytes.size() == key.size()) {
        std::memcpy(key.data(), bytes.data(), key.size());
    }
    return key;
}

// Reports every mismatch of one step, naming it, without stopping the run.
class StepCheck {
public:
    explicit StepCheck(const std::string& where) : where_(where) {
    }

    void fail(const std::string& what) {
        failed_ = true;
        test::report_failure(__FILE__, __LINE__, where_ + ": " + what);
    }

    void fail_all(const std::vector<std::string>& problems) {
        for (const std::string& problem : problems) {
            fail(problem);
        }
    }

    template <typename Value>
    void equal(const std::string& field, const Value& actual, const Value& expected) {
        if (!(actual == expected)) {
            fail(field + " is " + test::describe_value(actual) + ", expected " +
                 test::describe_value(expected));
        }
    }

    bool failed() const {
        return failed_;
    }

private:
    std::string where_;
    bool failed_ = false;
};

// Compares one decoded message with a vector's `fields` object, collecting problems.
class FieldMatcher {
public:
    FieldMatcher(const JsonValue& expected, const std::string& prefix,
                 std::vector<std::string>& problems)
        : expected_(expected), prefix_(prefix), problems_(problems) {
    }

    void bytes(const char* name, std::size_t size, const uint8_t* data) {
        const std::string actual = hex_from_bytes(data, size);
        if (expected_.has(name)) {
            matched_ = matched_ + 1;
            mismatch_unless(name, actual, expected_.at(name).as_string());
        } else {
            mismatch_unless(name, actual, std::string());
        }
    }

    void number(const char* name, uint64_t actual) {
        uint64_t expected = 0;
        if (expected_.has(name)) {
            matched_ = matched_ + 1;
            expected = expected_.at(name).as_uint64();
        }
        mismatch_unless(name, test::describe_value(actual), test::describe_value(expected));
    }

    void boolean(const char* name, bool actual) {
        bool expected = false;
        if (expected_.has(name)) {
            matched_ = matched_ + 1;
            expected = expected_.at(name).as_boolean();
        }
        mismatch_unless(name, std::string(actual ? "true" : "false"),
                        std::string(expected ? "true" : "false"));
    }

    // A message field: whether the vector lists it, against whether it is set. True when both
    // say it is there, for the caller to compare its fields with sub().
    bool message(const char* name, bool present) {
        const bool listed = expected_.has(name);
        if (listed) {
            matched_ = matched_ + 1;
        }
        if (listed != present) {
            problems_.push_back(prefix_ + name + (present ? " is set, expected absent"
                                                          : " is absent, expected set"));
        }
        return listed && present;
    }

    const JsonValue& sub(const char* name) const {
        return expected_.at(name);
    }

    std::string sub_prefix(const char* name) const {
        return prefix_ + name + ".";
    }

    // Every name the vector lists was one this comparator knows.
    void finish() {
        if (expected_.size() != matched_) {
            problems_.push_back(prefix_ + "the vector lists " +
                                test::describe_value(expected_.size()) + " fields and " +
                                test::describe_value(matched_) + " are known to the runner");
        }
    }

private:
    void mismatch_unless(const char* name, const std::string& actual, const std::string& expected) {
        if (actual != expected) {
            problems_.push_back(prefix_ + name + " is " + (actual.empty() ? "(empty)" : actual) +
                                ", expected " + (expected.empty() ? "(empty)" : expected));
        }
    }

    const JsonValue& expected_;
    std::string prefix_;
    std::vector<std::string>& problems_;
    std::size_t matched_ = 0;
};

inline void compare_command_result(const JsonValue& expected, const obduck_ctl_CommandResult& actual,
                                   const std::string& prefix, std::vector<std::string>& problems) {
    FieldMatcher match(expected, prefix, problems);
    match.number("request_id", actual.request_id);
    match.number("status", static_cast<uint64_t>(actual.status));
    match.number("detail_code", actual.detail_code);
    match.number("state_revision", actual.state_revision);
    // Diagnostic only and never compared by a receiver; these answers carry none.
    if (actual.human_detail[0] != '\0') {
        problems.push_back(prefix + "human_detail is set");
    }
    match.finish();
}

// Challenge IDs as the vector files fix them: SHA-256(ASCII "obduck/<tag>/challenge/<n>")[0:16]
// for n = 1, 2, ... across a whole scenario, one per 16-byte draw.
class ChallengeDraws : public RandomSource {
public:
    explicit ChallengeDraws(const std::string& tag) : tag_(tag) {
    }

    bool fill(uint8_t* out, std::size_t length) override {
        if (length != 16) {
            wrong_length_ = true;
            return false;
        }
        counter_ = counter_ + 1;
        const std::string text = "obduck/" + tag_ + "/challenge/" + std::to_string(counter_);
        crypto::Sha256Digest digest = {};
        crypto::sha256(reinterpret_cast<const uint8_t*>(text.data()), text.size(), digest);
        std::memcpy(out, digest.data(), length);
        return true;
    }

    // A scenario starts the sequence again.
    void restart() {
        counter_ = 0;
    }

    bool wrong_length() const {
        return wrong_length_;
    }

private:
    std::string tag_;
    uint32_t counter_ = 0;
    bool wrong_length_ = false;
};

// Answer nonces, which no vector compares: distinct, so a repeated nonce would still show.
class NonceDraws : public RandomSource {
public:
    bool fill(uint8_t* out, std::size_t length) override {
        counter_ = counter_ + 1;
        for (std::size_t index = 0; index < length; index = index + 1) {
            out[index] = static_cast<uint8_t>((counter_ >> (8 * (index % 4))) ^ (0x5A + index));
        }
        return true;
    }

private:
    uint32_t counter_ = 0;
};

// The header and the open of a sealed answer: the request's purpose, target -> Console, the
// expected kind, the target's own IDs, a length that is the header's, and a tag that verifies
// under the purpose's target -> Console key and not under its Console -> target key. True with
// the plaintext in `body_out` when all of that holds.
inline bool open_sealed_answer(StepCheck& check, const Answer& answer, uint8_t purpose,
                               uint8_t expected_kind, const Id& project_id, const Id& target_id,
                               const crypto::AeadKey& answer_key,
                               const crypto::AeadKey& request_key,
                               std::vector<uint8_t>& body_out) {
    if (answer.kind != AnswerKind::SEALED) {
        check.fail("the answer is " +
                   std::string(answer.kind == AnswerKind::NONE ? "nothing" : "a plain CommandResult") +
                   ", expected a sealed envelope");
        return false;
    }
    if (answer.length < MIN_ENVELOPE_BYTES) {
        check.fail("the sealed answer is " + test::describe_value(answer.length) + " bytes");
        return false;
    }
    Header header;
    read_header(answer.bytes, header);
    const bool before = check.failed();
    check.equal<uint32_t>("answer magic", header.magic, MAGIC);
    check.equal<uint32_t>("answer major", header.major, MAJOR);
    check.equal<uint32_t>("answer minor", header.minor, MINOR);
    check.equal<uint32_t>("answer purpose", header.purpose, purpose);
    check.equal<uint32_t>("answer direction", header.direction,
                          static_cast<uint8_t>(Direction::TARGET_TO_CONSOLE));
    check.equal<uint32_t>("answer kind", header.kind, expected_kind);
    check.equal<std::string>("answer project_id", hex_from_bytes(header.project_id.data(), 16),
                             hex_from_bytes(project_id.data(), 16));
    check.equal<std::string>("answer target_id", hex_from_bytes(header.target_id.data(), 16),
                             hex_from_bytes(target_id.data(), 16));
    check.equal<std::size_t>("answer length", answer.length,
                             MIN_ENVELOPE_BYTES + static_cast<std::size_t>(header.body_length));
    if (check.failed() != before) {
        return false;
    }

    uint8_t body[MAX_BODY_BYTES] = {};
    std::size_t body_length = 0;
    if (open(request_key, answer.bytes, answer.length, body, body_length)) {
        check.fail("the answer opens under the Console -> target key: it could be reflected");
        return false;
    }
    if (!open(answer_key, answer.bytes, answer.length, body, body_length)) {
        check.fail("the answer's tag does not verify under the target -> Console key");
        return false;
    }
    body_out.assign(body, body + body_length);
    return true;
}

// The status and detail names an expectation gives, against the numbers its answer carries.
inline void check_names(StepCheck& check, const JsonValue& constants, const JsonValue& expect,
                        uint32_t status, uint32_t detail_code) {
    if (!expect.has("status")) {
        return;
    }
    check.equal("status (named " + expect.at("status").as_string() + ")", status,
                u32_at(constants.at("status_codes"), expect.at("status").as_string().c_str()));
    check.equal("detail_code (named " + expect.at("detail").as_string() + ")", detail_code,
                u32_at(constants.at("detail_codes"), expect.at("detail").as_string().c_str()));
}

// The plain CommandResult a refusal before the envelope opens is.
inline void check_plain_answer(StepCheck& check, const JsonValue& constants,
                               const JsonValue& expect, const Answer& answer) {
    if (answer.kind != AnswerKind::PLAIN_RESULT) {
        check.fail("the answer is " +
                   std::string(answer.kind == AnswerKind::NONE ? "nothing" : "sealed") +
                   ", expected a plain CommandResult");
        return;
    }
    obduck_ctl_CommandResult result = obduck_ctl_CommandResult_init_zero;
    if (!decode_body(obduck_ctl_CommandResult_fields, answer.bytes, answer.length, &result)) {
        check.fail("the plain answer is not a CommandResult: " +
                   hex_from_bytes(answer.bytes, answer.length));
        return;
    }
    std::vector<std::string> problems;
    compare_command_result(expect.at("result"), result, "result.", problems);
    check.fail_all(problems);
    check_names(check, constants, expect, static_cast<uint32_t>(result.status), result.detail_code);
}

// The detail codes the component writes, against the registry numbers the vector file lists.
inline void check_detail_registry(const JsonValue& constants) {
    struct Named {
        const char* name;
        DetailCode code;
    };
    const Named named[] = {
        {"NONE", DetailCode::NONE},
        {"MALFORMED_PAYLOAD", DetailCode::MALFORMED_PAYLOAD},
        {"WRONG_TARGET", DetailCode::WRONG_TARGET},
        {"ROLLBACK_REVISION", DetailCode::ROLLBACK_REVISION},
        {"INVALID_IDENTIFIER", DetailCode::INVALID_IDENTIFIER},
        {"UNKNOWN_MESSAGE_TYPE", DetailCode::UNKNOWN_MESSAGE_TYPE},
        {"BUNDLE_CONTENT_INVALID", DetailCode::BUNDLE_CONTENT_INVALID},
        {"ENVELOPE_AUTH_FAILED", DetailCode::ENVELOPE_AUTH_FAILED},
        {"CHALLENGE_UNKNOWN", DetailCode::CHALLENGE_UNKNOWN},
        {"CHALLENGE_EXPIRED", DetailCode::CHALLENGE_EXPIRED},
        {"DEADLINE_EXPIRED", DetailCode::DEADLINE_EXPIRED},
        {"DEADLINE_TOO_FAR", DetailCode::DEADLINE_TOO_FAR},
        {"STATE_REVISION_MISMATCH", DetailCode::STATE_REVISION_MISMATCH},
        {"REVISION_CONFLICT", DetailCode::REVISION_CONFLICT},
        {"TRANSACTION_CONFLICT", DetailCode::TRANSACTION_CONFLICT},
        {"MEMBER_CONFLICT", DetailCode::MEMBER_CONFLICT},
        {"BASE_CONFIGURATION_MISMATCH", DetailCode::BASE_CONFIGURATION_MISMATCH},
    };
    const JsonValue& details = constants.at("detail_codes");
    for (const Named& entry : named) {
        StepCheck check(std::string("detail code ") + entry.name);
        check.equal("number", static_cast<uint32_t>(entry.code), u32_at(details, entry.name));
    }
    const JsonValue& statuses = constants.at("status_codes");
    StepCheck check("status codes");
    check.equal("OK", static_cast<uint32_t>(obduck_ctl_StatusCode_STATUS_CODE_OK),
                u32_at(statuses, "OK"));
    check.equal("INVALID_ARGUMENT",
                static_cast<uint32_t>(obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT),
                u32_at(statuses, "INVALID_ARGUMENT"));
    check.equal("UNSUPPORTED", static_cast<uint32_t>(obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED),
                u32_at(statuses, "UNSUPPORTED"));
    check.equal("WRONG_STATE", static_cast<uint32_t>(obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE),
                u32_at(statuses, "WRONG_STATE"));
    check.equal("PERMISSION_DENIED",
                static_cast<uint32_t>(obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED),
                u32_at(statuses, "PERMISSION_DENIED"));
    check.equal("UNSUPPORTED_MAJOR",
                static_cast<uint32_t>(obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED_MAJOR),
                u32_at(statuses, "UNSUPPORTED_MAJOR"));
}

// The constants every runner relies on, against the file's.
inline void check_format_constants(const JsonValue& constants) {
    StepCheck check("constants");
    check.equal("magic", static_cast<uint32_t>(MAGIC), u32_at(constants, "magic"));
    check.equal("major", static_cast<uint32_t>(MAJOR), u32_at(constants, "major"));
    check.equal("minor", static_cast<uint32_t>(MINOR), u32_at(constants, "minor"));
    check.equal("header_bytes", static_cast<uint32_t>(HEADER_BYTES), u32_at(constants, "header_bytes"));
    check.equal("tag_bytes", static_cast<uint32_t>(TAG_BYTES), u32_at(constants, "tag_bytes"));
    check.equal("max_body_bytes", static_cast<uint32_t>(MAX_BODY_BYTES),
                u32_at(constants, "max_body_bytes"));
    const JsonValue& purposes = constants.at("purposes");
    check.equal("ROSTER", static_cast<uint32_t>(Purpose::ROSTER), u32_at(purposes, "ROSTER"));
    check.equal("RUNTIME", static_cast<uint32_t>(Purpose::RUNTIME), u32_at(purposes, "RUNTIME"));
    check.equal("MANAGEMENT", static_cast<uint32_t>(Purpose::MANAGEMENT),
                u32_at(purposes, "MANAGEMENT"));
    const JsonValue& directions = constants.at("directions");
    check.equal("CONSOLE_TO_TARGET", static_cast<uint32_t>(Direction::CONSOLE_TO_TARGET),
                u32_at(directions, "CONSOLE_TO_TARGET"));
    check.equal("TARGET_TO_CONSOLE", static_cast<uint32_t>(Direction::TARGET_TO_CONSOLE),
                u32_at(directions, "TARGET_TO_CONSOLE"));
    check_detail_registry(constants);
}

// Seals `body_hex` behind the header the envelope carries and compares the bytes with it. A
// step that tampered a byte is resealed with that byte restored, and the tamper put back.
inline void check_reseal(StepCheck& check, const JsonValue& step, const crypto::AeadKey& key) {
    std::vector<uint8_t> envelope = step.at("envelope_hex").as_bytes_from_hex();
    if (envelope.size() < MIN_ENVELOPE_BYTES) {
        check.fail("the request envelope is too short to reseal");
        return;
    }
    std::size_t tampered_offset = envelope.size();
    uint8_t tampered_xor = 0;
    if (step.has("tampered_offset")) {
        tampered_offset = static_cast<std::size_t>(step.at("tampered_offset").as_uint64());
        tampered_xor = static_cast<uint8_t>(step.at("tampered_xor").as_uint64());
        envelope[tampered_offset] = static_cast<uint8_t>(envelope[tampered_offset] ^ tampered_xor);
    }
    Header header;
    read_header(envelope.data(), header);
    const std::vector<uint8_t> body = step.at("body").at("body_hex").as_bytes_from_hex();
    uint8_t sealed[MAX_ENVELOPE_BYTES] = {};
    const std::size_t length =
        seal(key, header, body.data(), body.size(), sealed, sizeof(sealed));
    if (length == 0) {
        check.fail("the request body does not seal");
        return;
    }
    if (tampered_offset < length) {
        sealed[tampered_offset] = static_cast<uint8_t>(sealed[tampered_offset] ^ tampered_xor);
    }
    check.equal<std::string>("resealed request", hex_from_bytes(sealed, length),
                             step.at("envelope_hex").as_string());
}

}  // namespace test_support
}  // namespace e2e_envelope
}  // namespace obduck
