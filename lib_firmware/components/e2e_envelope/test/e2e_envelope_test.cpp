// e2e_envelope driven directly: the header's layout, the seal and the open, the checks before
// an envelope opens in their order, and the challenge table's bounds. The vector files are run
// by hub_admin's and gauge_management's runners; these are the cases a vector cannot reach,
// such as an envelope one byte short or a failed random draw.

#include "obduck/e2e_envelope/challenges.hpp"
#include "obduck/e2e_envelope/envelope.hpp"
#include "obduck/e2e_envelope/keys.hpp"

#include "obduck_test.hpp"

#include <cstring>
#include <ostream>
#include <vector>

namespace obduck {
namespace e2e_envelope {

// For the harness's messages: a detail code as its registry number.
std::ostream& operator<<(std::ostream& stream, DetailCode detail) {
    return stream << static_cast<uint32_t>(detail);
}

}  // namespace e2e_envelope
}  // namespace obduck

using namespace obduck;
using namespace obduck::e2e_envelope;

namespace {

const Id PROJECT = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                    0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
const Id TARGET = {0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87,
                   0x98, 0xa9, 0xba, 0xbc, 0xbd, 0xdc, 0xed, 0xfe};

crypto::AeadKey key_of(uint8_t seed) {
    crypto::AeadKey key = {};
    for (std::size_t index = 0; index < key.size(); index = index + 1) {
        key[index] = static_cast<uint8_t>(seed + index);
    }
    return key;
}

class CountingRandom : public RandomSource {
public:
    bool fill(uint8_t* out, std::size_t length) override {
        if (fail) {
            return false;
        }
        counter = counter + 1;
        for (std::size_t index = 0; index < length; index = index + 1) {
            out[index] = static_cast<uint8_t>(counter + index);
        }
        return true;
    }

    bool fail = false;
    uint8_t counter = 0;
};

bool serves_roster_requests(uint8_t purpose, uint8_t kind) {
    return purpose == static_cast<uint8_t>(Purpose::ROSTER) &&
           (kind == KIND_ADMIN_CHALLENGE_REQUEST || kind == KIND_ROSTER_REQUEST);
}

// A roster request envelope with a 3-byte body.
std::vector<uint8_t> request_envelope(const crypto::AeadKey& key) {
    Header header;
    header.purpose = static_cast<uint8_t>(Purpose::ROSTER);
    header.direction = static_cast<uint8_t>(Direction::CONSOLE_TO_TARGET);
    header.kind = KIND_ROSTER_REQUEST;
    header.project_id = PROJECT;
    header.target_id = TARGET;
    header.nonce.fill(0x42);
    const uint8_t body[3] = {0x18, 0x07, 0x00};
    std::vector<uint8_t> out(MAX_ENVELOPE_BYTES);
    out.resize(seal(key, header, body, sizeof(body), out.data(), out.size()));
    return out;
}

Outcome gate(const std::vector<uint8_t>& envelope) {
    Header header;
    Outcome refusal;
    if (check_before_open(envelope.data(), envelope.size(), PROJECT, TARGET,
                          &serves_roster_requests, header, refusal)) {
        return OUTCOME_OK;
    }
    return refusal;
}

}  // namespace

OBDUCK_TEST(the_header_is_52_bytes_in_the_documented_order) {
    Header header;
    header.purpose = 0x02;
    header.direction = 0x01;
    header.kind = 0x01;
    header.body_length = 0x0134;
    header.project_id = PROJECT;
    header.target_id = TARGET;
    header.nonce.fill(0x99);
    uint8_t out[HEADER_BYTES] = {};
    write_header(header, out);
    OBDUCK_CHECK_EQ(out[0], 0xAE);
    OBDUCK_CHECK_EQ(out[1], 1);
    OBDUCK_CHECK_EQ(out[2], 0);
    OBDUCK_CHECK_EQ(out[3], 0x02);
    OBDUCK_CHECK_EQ(out[4], 0x01);
    OBDUCK_CHECK_EQ(out[5], 0x01);
    // body_length is little-endian.
    OBDUCK_CHECK_EQ(out[6], 0x34);
    OBDUCK_CHECK_EQ(out[7], 0x01);
    OBDUCK_CHECK(std::memcmp(out + 8, PROJECT.data(), 16) == 0);
    OBDUCK_CHECK(std::memcmp(out + 24, TARGET.data(), 16) == 0);
    OBDUCK_CHECK_EQ(out[40], 0x99);
    OBDUCK_CHECK_EQ(out[51], 0x99);

    Header read;
    read_header(out, read);
    OBDUCK_CHECK_EQ(read.body_length, 0x0134);
    OBDUCK_CHECK(read.project_id == PROJECT);
    OBDUCK_CHECK(read.target_id == TARGET);
}

OBDUCK_TEST(a_sealed_envelope_opens_only_under_its_key_and_header) {
    const crypto::AeadKey key = key_of(1);
    std::vector<uint8_t> envelope = request_envelope(key);
    OBDUCK_CHECK_EQ(envelope.size(), MIN_ENVELOPE_BYTES + 3);

    uint8_t body[MAX_BODY_BYTES] = {};
    std::size_t length = 0;
    OBDUCK_CHECK(open(key, envelope.data(), envelope.size(), body, length));
    OBDUCK_CHECK_EQ(length, static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(body[0], 0x18);

    OBDUCK_CHECK(!open(key_of(2), envelope.data(), envelope.size(), body, length));
    // Every header byte is AAD.
    for (std::size_t offset = 0; offset < HEADER_BYTES; offset = offset + 1) {
        std::vector<uint8_t> tampered = envelope;
        tampered[offset] = static_cast<uint8_t>(tampered[offset] ^ 0x01);
        if (offset == 6 || offset == 7) {
            continue;  // a changed length is refused for its length before the tag
        }
        OBDUCK_CHECK(!open(key, tampered.data(), tampered.size(), body, length));
    }
    // Truncated or extended bytes are refused.
    std::vector<uint8_t> shorter(envelope.begin(), envelope.end() - 1);
    OBDUCK_CHECK(!open(key, shorter.data(), shorter.size(), body, length));
    std::vector<uint8_t> longer = envelope;
    longer.push_back(0);
    OBDUCK_CHECK(!open(key, longer.data(), longer.size(), body, length));
}

OBDUCK_TEST(a_body_over_512_bytes_does_not_seal) {
    std::vector<uint8_t> body(MAX_BODY_BYTES + 1, 0x11);
    std::vector<uint8_t> out(MAX_ENVELOPE_BYTES + 16);
    Header header;
    OBDUCK_CHECK_EQ(seal(key_of(1), header, body.data(), body.size(), out.data(), out.size()),
                    static_cast<std::size_t>(0));
    body.resize(MAX_BODY_BYTES);
    OBDUCK_CHECK_EQ(seal(key_of(1), header, body.data(), body.size(), out.data(), out.size()),
                    MAX_ENVELOPE_BYTES);
    // Not enough room is a refusal, not a short envelope.
    OBDUCK_CHECK_EQ(seal(key_of(1), header, body.data(), body.size(), out.data(),
                         MAX_ENVELOPE_BYTES - 1),
                    static_cast<std::size_t>(0));
}

OBDUCK_TEST(the_checks_before_the_envelope_opens_run_in_order) {
    const std::vector<uint8_t> good = request_envelope(key_of(1));
    OBDUCK_CHECK(gate(good).ok());

    // 1. 67 bytes, and a wrong magic.
    std::vector<uint8_t> envelope(good.begin(), good.begin() + 67);
    OBDUCK_CHECK_EQ(gate(envelope).detail, DetailCode::MALFORMED_PAYLOAD);
    envelope = good;
    envelope[0] = 0xAF;
    envelope[1] = 2;  // a wrong major as well: the magic comes first
    OBDUCK_CHECK_EQ(gate(envelope).status, obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT);

    // 2. The major, before the length.
    envelope = good;
    envelope[1] = 2;
    envelope.push_back(0);
    OBDUCK_CHECK_EQ(gate(envelope).status, obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED_MAJOR);
    OBDUCK_CHECK_EQ(gate(envelope).detail, DetailCode::NONE);

    // 3. The length, before the target.
    envelope = good;
    envelope.push_back(0);
    envelope[8] = static_cast<uint8_t>(envelope[8] ^ 1);
    OBDUCK_CHECK_EQ(gate(envelope).detail, DetailCode::MALFORMED_PAYLOAD);
    envelope = good;
    envelope[6] = 0x01;
    envelope[7] = 0x02;  // 513
    OBDUCK_CHECK_EQ(gate(envelope).detail, DetailCode::MALFORMED_PAYLOAD);

    // 4. Project and target, before the direction.
    envelope = good;
    envelope[8] = static_cast<uint8_t>(envelope[8] ^ 1);
    envelope[4] = 0x02;
    OBDUCK_CHECK_EQ(gate(envelope).detail, DetailCode::WRONG_TARGET);
    envelope = good;
    envelope[39] = static_cast<uint8_t>(envelope[39] ^ 1);
    OBDUCK_CHECK_EQ(gate(envelope).detail, DetailCode::WRONG_TARGET);

    // 5. The direction, before the purpose.
    envelope = good;
    envelope[4] = 0x02;
    envelope[3] = 0x03;
    OBDUCK_CHECK_EQ(gate(envelope).status, obduck_ctl_StatusCode_STATUS_CODE_INVALID_ARGUMENT);
    OBDUCK_CHECK_EQ(gate(envelope).detail, DetailCode::MALFORMED_PAYLOAD);

    // 6. A purpose not served, and an answer kind as a request.
    envelope = good;
    envelope[3] = 0x03;
    OBDUCK_CHECK_EQ(gate(envelope).detail, DetailCode::UNKNOWN_MESSAGE_TYPE);
    envelope = good;
    envelope[5] = KIND_ROSTER_RESULT;
    OBDUCK_CHECK_EQ(gate(envelope).status, obduck_ctl_StatusCode_STATUS_CODE_UNSUPPORTED);

    // A minor this build does not know is still opened: only the major gates.
    envelope = good;
    envelope[2] = 7;
    OBDUCK_CHECK(gate(envelope).ok());
}

OBDUCK_TEST(a_plain_refusal_is_a_command_result_with_no_request_or_state) {
    Answer answer;
    Outcome refusal;
    refusal.status = obduck_ctl_StatusCode_STATUS_CODE_PERMISSION_DENIED;
    refusal.detail = DetailCode::ENVELOPE_AUTH_FAILED;
    OBDUCK_CHECK(answer_plain(refusal, answer));
    OBDUCK_CHECK(answer.kind == AnswerKind::PLAIN_RESULT);
    obduck_ctl_CommandResult result = obduck_ctl_CommandResult_init_zero;
    OBDUCK_CHECK(decode_body(obduck_ctl_CommandResult_fields, answer.bytes, answer.length, &result));
    OBDUCK_CHECK_EQ(result.request_id, 0u);
    OBDUCK_CHECK_EQ(static_cast<uint32_t>(result.status), 4u);
    OBDUCK_CHECK_EQ(result.detail_code, 28u);
    OBDUCK_CHECK_EQ(result.state_revision, 0u);
}

OBDUCK_TEST(a_failed_nonce_draw_sends_nothing) {
    CountingRandom random;
    random.fail = true;
    obduck_ctl_CommandResult message = obduck_ctl_CommandResult_init_zero;
    message.request_id = 5;
    uint8_t scratch[MAX_BODY_BYTES] = {};
    Answer answer;
    OBDUCK_CHECK(!seal_answer(key_of(1), Purpose::RUNTIME, KIND_RUNTIME_RESULT, PROJECT, TARGET,
                              obduck_ctl_CommandResult_fields, &message, random, scratch,
                              OUTCOME_OK, answer));
    OBDUCK_CHECK(answer.kind == AnswerKind::NONE);
    OBDUCK_CHECK_EQ(answer.length, static_cast<std::size_t>(0));

    random.fail = false;
    OBDUCK_CHECK(seal_answer(key_of(1), Purpose::RUNTIME, KIND_RUNTIME_RESULT, PROJECT, TARGET,
                             obduck_ctl_CommandResult_fields, &message, random, scratch,
                             OUTCOME_OK, answer));
    OBDUCK_CHECK(answer.kind == AnswerKind::SEALED);
    Header header;
    read_header(answer.bytes, header);
    OBDUCK_CHECK_EQ(header.direction, static_cast<uint8_t>(Direction::TARGET_TO_CONSOLE));
    OBDUCK_CHECK(header.target_id == TARGET);
}

OBDUCK_TEST(challenges_are_one_use_bounded_and_rate_limited) {
    CountingRandom random;
    ChallengeTable table(random);
    BootNonce boot = {};
    boot.fill(0xB0);
    BootNonce other_boot = {};
    other_boot.fill(0xE0);

    ChallengeId ids[6] = {};
    uint64_t expires = 0;
    for (std::size_t index = 0; index < 4; index = index + 1) {
        OBDUCK_CHECK(table.issue(1000000 + index * 300000, ids[index], expires) ==
                     IssueResult::ISSUED);
    }
    OBDUCK_CHECK_EQ(expires, 1900000u + CHALLENGE_LIFETIME_US);
    OBDUCK_CHECK_EQ(table.outstanding(), static_cast<std::size_t>(4));

    // A fifth, 1.2 s after the first, is within the rate and evicts the oldest.
    OBDUCK_CHECK(table.issue(2200000, ids[4], expires) == IssueResult::ISSUED);
    OBDUCK_CHECK_EQ(table.outstanding(), static_cast<std::size_t>(4));
    OBDUCK_CHECK(table.redeem(ids[0].data(), 16, boot.data(), 16, boot, 2300000).detail ==
                 DetailCode::CHALLENGE_UNKNOWN);

    // One use.
    OBDUCK_CHECK(table.redeem(ids[4].data(), 16, boot.data(), 16, boot, 2300000).ok());
    OBDUCK_CHECK(table.redeem(ids[4].data(), 16, boot.data(), 16, boot, 2300000).detail ==
                 DetailCode::CHALLENGE_UNKNOWN);

    // Another boot's nonce, and a short one, consume the challenge.
    const Outcome wrong_boot = table.redeem(ids[1].data(), 16, other_boot.data(), 16, boot, 2400000);
    OBDUCK_CHECK(wrong_boot.status == obduck_ctl_StatusCode_STATUS_CODE_WRONG_STATE);
    OBDUCK_CHECK(wrong_boot.detail == DetailCode::NONE);
    OBDUCK_CHECK(table.redeem(ids[1].data(), 16, boot.data(), 16, boot, 2400000).detail ==
                 DetailCode::CHALLENGE_UNKNOWN);
    OBDUCK_CHECK(table.redeem(ids[2].data(), 16, boot.data(), 15, boot, 2400000).detail ==
                 DetailCode::NONE);

    // Expiry is inclusive, and an expired challenge is consumed too.
    const uint64_t third_expiry = 1900000 + CHALLENGE_LIFETIME_US;
    OBDUCK_CHECK(table.redeem(ids[3].data(), 16, boot.data(), 16, boot, third_expiry).ok());

    // A challenge ID of another length names nothing, and consumes nothing.
    table.clear();
    OBDUCK_CHECK(table.issue(100000000, ids[5], expires) == IssueResult::ISSUED);
    OBDUCK_CHECK(table.redeem(ids[5].data(), 15, boot.data(), 16, boot, 100000001).detail ==
                 DetailCode::CHALLENGE_UNKNOWN);
    OBDUCK_CHECK(table.redeem(ids[5].data(), 16, boot.data(), 16, boot, 100000000 +
                                                                       CHALLENGE_LIFETIME_US + 1)
                     .detail == DetailCode::CHALLENGE_EXPIRED);

    // Four in one second, then a fifth dropped; a failed draw issues nothing.
    table.clear();
    for (std::size_t index = 0; index < 4; index = index + 1) {
        OBDUCK_CHECK(table.issue(200000000 + index * 100000, ids[index], expires) ==
                     IssueResult::ISSUED);
    }
    OBDUCK_CHECK(table.issue(200400000, ids[4], expires) == IssueResult::RATE_LIMITED);
    OBDUCK_CHECK(table.issue(200999999, ids[4], expires) == IssueResult::RATE_LIMITED);
    random.fail = true;
    OBDUCK_CHECK(table.issue(201000000, ids[4], expires) == IssueResult::RANDOM_FAILED);
    random.fail = false;
    OBDUCK_CHECK(table.issue(201000000, ids[4], expires) == IssueResult::ISSUED);

    // A boot clears everything.
    table.clear();
    OBDUCK_CHECK_EQ(table.outstanding(), static_cast<std::size_t>(0));
    OBDUCK_CHECK(table.redeem(ids[4].data(), 16, boot.data(), 16, boot, 201000001).detail ==
                 DetailCode::CHALLENGE_UNKNOWN);
}

OBDUCK_TEST(the_key_context_runs_extract_and_one_expand_per_label) {
    RootKey root = {};
    root.fill(0x60);
    KeyContext context;
    crypto::AeadKey key = {};
    OBDUCK_CHECK(!context.expand("label/v1", key));
    context.begin("salt/v1", PROJECT, TARGET, root);
    OBDUCK_CHECK(context.is_established());
    crypto::AeadKey first = {};
    crypto::AeadKey second = {};
    OBDUCK_CHECK(context.expand("a/v1", first));
    OBDUCK_CHECK(context.expand("b/v1", second));
    OBDUCK_CHECK(first != second);

    // The salt is SHA-256(label || 0x00 || project || target).
    uint8_t input[8 + 32] = {};
    std::memcpy(input, "salt/v1", 7);
    input[7] = 0x00;
    std::memcpy(input + 8, PROJECT.data(), 16);
    std::memcpy(input + 24, TARGET.data(), 16);
    crypto::Sha256Digest salt = {};
    crypto::sha256(input, sizeof(input), salt);
    OBDUCK_CHECK(salt == context.salt());

    context.wipe();
    OBDUCK_CHECK(!context.is_established());
    OBDUCK_CHECK(!context.expand("a/v1", key));
}
