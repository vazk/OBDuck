#pragma once

// The V1 end-to-end envelope (D-097, D-098): one format for every message between the Console
// and a target that the Bridge relays. Normative: docs/14-wire-format.md section "V1 end-to-end
// envelopes - frozen". The Hub terminates the roster and runtime purposes (hub_admin, vector
// class 10) and a Gauge the management purpose (gauge_management, class 11). The Bridge relays
// the bytes and links none of this: it holds no key that opens one.
//
//   off  size  field
//     0  u8    magic        0xAE, frozen forever
//     1  u8    major        1
//     2  u8    minor        0
//     3  u8    purpose      0x01 roster, 0x02 runtime, 0x03 management
//     4  u8    direction    0x01 Console -> target, 0x02 target -> Console
//     5  u8    kind         per purpose
//     6  u16   body_length  little-endian, the ciphertext's length, 0 to 512
//     8  16 B  project_id
//    24  16 B  target_id    the target's stable ID in both directions; the Bridge routes by it
//    40  12 B  nonce        from the sender's CSPRNG, fresh for every envelope
//    52  n     ciphertext   ChaCha20-Poly1305 of the protobuf body (schema/admin.proto)
//  52+n  16 B  tag          AAD = bytes 0 to 51
//
// RANDOM NONCES. A key protects at most thousands of envelopes over a project's life, far
// below the 2^32 bound for random 96-bit nonces, and a Console keeps no state across restarts
// (D-064's reasoning). A sender whose random source fails sends nothing: every function here
// that draws a nonce answers nothing when the draw fails.
//
// BEFORE THE ENVELOPE OPENS a target checks, in this order, and answers each refusal with a
// plain, unauthenticated CommandResult (request ID 0, state revision 0) that consumes nothing:
//
//   1. shorter than 68 bytes, or magic not 0xAE           INVALID_ARGUMENT   MALFORMED_PAYLOAD
//   2. major not 1                                        UNSUPPORTED_MAJOR  NONE
//   3. body_length over 512, or not the length that came  INVALID_ARGUMENT   MALFORMED_PAYLOAD
//   4. project_id or target_id not the target's           INVALID_ARGUMENT   WRONG_TARGET
//   5. direction not Console -> target                    INVALID_ARGUMENT   MALFORMED_PAYLOAD
//   6. a purpose the target does not serve, or a kind     UNSUPPORTED        UNKNOWN_MESSAGE_TYPE
//      that is not one of the purpose's requests
//   7. the tag does not verify under the purpose's        PERMISSION_DENIED  ENVELOPE_AUTH_FAILED
//      Console -> target key
//
// check_before_open() is steps 1 to 6 and open() step 7. None of these refusals is
// authenticated, so the Console reads each as an unknown outcome until a sealed answer settles
// it (D-098). Every answer after the envelope opens is sealed under the purpose's
// target -> Console key, and a key of one purpose or direction cannot open another's envelope.
//
// No allocation. Every function works in caller storage.

#include "obduck/crypto/crypto.hpp"

#include "control.pb.h"

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace e2e_envelope {

constexpr uint8_t MAGIC = 0xAE;
constexpr uint8_t MAJOR = 1;
constexpr uint8_t MINOR = 0;

constexpr std::size_t ID_BYTES = 16;
constexpr std::size_t HEADER_BYTES = 52;
constexpr std::size_t TAG_BYTES = crypto::AEAD_TAG_BYTES;
constexpr std::size_t MAX_BODY_BYTES = 512;
constexpr std::size_t MIN_ENVELOPE_BYTES = HEADER_BYTES + TAG_BYTES;
constexpr std::size_t MAX_ENVELOPE_BYTES = MIN_ENVELOPE_BYTES + MAX_BODY_BYTES;

static_assert(MIN_ENVELOPE_BYTES == 68, "docs/14: an envelope is at least 68 bytes");
static_assert(MAX_ENVELOPE_BYTES == 580, "docs/14: an envelope is at most 580 bytes");

enum class Purpose : uint8_t {
    ROSTER = 0x01,
    RUNTIME = 0x02,
    MANAGEMENT = 0x03
};

enum class Direction : uint8_t {
    CONSOLE_TO_TARGET = 0x01,
    TARGET_TO_CONSOLE = 0x02
};

// `kind`, per purpose. Odd kinds are requests and even kinds their answers.
constexpr uint8_t KIND_ADMIN_CHALLENGE_REQUEST = 0x01;
constexpr uint8_t KIND_ADMIN_CHALLENGE = 0x02;
constexpr uint8_t KIND_ROSTER_REQUEST = 0x03;
constexpr uint8_t KIND_ROSTER_RESULT = 0x04;

constexpr uint8_t KIND_RUNTIME_COMMAND = 0x01;
constexpr uint8_t KIND_RUNTIME_RESULT = 0x02;

constexpr uint8_t KIND_MANAGEMENT_CHALLENGE_REQUEST = 0x01;
constexpr uint8_t KIND_MANAGEMENT_CHALLENGE = 0x02;
constexpr uint8_t KIND_MANAGEMENT_REQUEST = 0x03;
constexpr uint8_t KIND_MANAGEMENT_RESULT = 0x04;

// A project ID or a stable device ID: raw 16 bytes, never a textual UUID.
using Id = std::array<uint8_t, ID_BYTES>;

// A 32-byte root a purpose's keys come from: project_admin_key or device_management_root.
using RootKey = std::array<uint8_t, 32>;

// The 52 cleartext bytes, as fields. read_header() checks nothing, so a header that names a
// major this build does not know is still readable; check_before_open() is what judges one.
struct Header {
    uint8_t magic = MAGIC;
    uint8_t major = MAJOR;
    uint8_t minor = MINOR;
    uint8_t purpose = 0;
    uint8_t direction = 0;
    uint8_t kind = 0;
    uint16_t body_length = 0;
    Id project_id = {};
    Id target_id = {};
    crypto::AeadNonce nonce = {};
};

void write_header(const Header& header, uint8_t* out);
void read_header(const uint8_t* data, Header& header_out);

// Seals `body` under `key` behind `header`, whose body_length is set to `body_length`. Writes
// header, ciphertext and tag to `out` and returns the envelope's length, or 0 when the body is
// over 512 bytes or `capacity` is too small.
std::size_t seal(const crypto::AeadKey& key, const Header& header, const uint8_t* body,
                 std::size_t body_length, uint8_t* out, std::size_t capacity);

// Opens an envelope whose length is the one its header declares. `body_out` must have room for
// the header's body_length, at most MAX_BODY_BYTES. False when the bytes are not that long or
// the tag does not verify under `key`; nothing is written to `body_out` then.
bool open(const crypto::AeadKey& key, const uint8_t* envelope, std::size_t length,
          uint8_t* body_out, std::size_t& body_length_out);

// The detail codes these envelopes answer with. The registry is usb_protocol::DetailCode's
// (docs/17-mvp-usb-protocol.md section "Refusal codes"), so one refusal reads the same over
// USB, ctl and an envelope; the runners pin each value against the vector files. Code 38,
// ALREADY_APPLIED, is registered and never sent: an already-applied answer is OK / NONE with a
// field (D-098), so it is not listed here.
enum class DetailCode : uint32_t {
    NONE = 0,
    MALFORMED_PAYLOAD = 6,
    WRONG_TARGET = 7,
    ROLLBACK_REVISION = 9,
    INVALID_IDENTIFIER = 21,
    UNKNOWN_MESSAGE_TYPE = 22,
    BUNDLE_CONTENT_INVALID = 23,
    ENVELOPE_AUTH_FAILED = 28,
    CHALLENGE_UNKNOWN = 29,
    CHALLENGE_EXPIRED = 30,
    DEADLINE_EXPIRED = 31,
    DEADLINE_TOO_FAR = 32,
    STATE_REVISION_MISMATCH = 33,
    REVISION_CONFLICT = 34,
    TRANSACTION_CONFLICT = 35,
    MEMBER_CONFLICT = 36,
    BASE_CONFIGURATION_MISMATCH = 37
};

// A status and its detail: what one check concluded.
struct Outcome {
    obduck_ctl_StatusCode status = obduck_ctl_StatusCode_STATUS_CODE_OK;
    DetailCode detail = DetailCode::NONE;

    bool ok() const {
        return status == obduck_ctl_StatusCode_STATUS_CODE_OK;
    }
};

constexpr Outcome OUTCOME_OK = {obduck_ctl_StatusCode_STATUS_CODE_OK, DetailCode::NONE};

// Does this target take a request of this purpose and kind? Answers kinds only: a purpose's
// answer kinds are never requests.
using RequestFilter = bool (*)(uint8_t purpose, uint8_t kind);

// Steps 1 to 6 above, in order. True with `header_out` filled when the envelope may be opened;
// false with the step's refusal in `refusal_out` otherwise.
bool check_before_open(const uint8_t* data, std::size_t length, const Id& project_id,
                       const Id& target_id, RequestFilter serves, Header& header_out,
                       Outcome& refusal_out);

// What a target answers one envelope with.
enum class AnswerKind : uint8_t {
    // Nothing: a dropped challenge request, or a random source that failed.
    NONE = 0,
    // A plain, unauthenticated obduck.ctl.CommandResult: a refusal before the envelope opened.
    // Over the radio it travels as a CommandResult (type 4); the Console reads it as an
    // unknown outcome (D-098).
    PLAIN_RESULT = 1,
    // An envelope of the purpose's answer kind, sealed under its target -> Console key.
    SEALED = 2
};

struct Answer {
    AnswerKind kind = AnswerKind::NONE;
    // The status and detail the answer carries, for the caller's counters. Nothing here is
    // read back from the bytes.
    Outcome outcome;
    std::size_t length = 0;
    uint8_t bytes[MAX_ENVELOPE_BYTES] = {};

    void clear() {
        kind = AnswerKind::NONE;
        outcome = OUTCOME_OK;
        length = 0;
    }
};

// A refusal before the envelope opens, as `answer_out`: a CommandResult with request ID 0 and
// state revision 0. False only when it would not encode, which leaves the answer NONE.
bool answer_plain(const Outcome& refusal, Answer& answer_out);

// The sender's CSPRNG. On the device it is the hardware RNG; a test supplies its own draws.
class RandomSource {
public:
    RandomSource() = default;
    virtual ~RandomSource() = default;

    RandomSource(const RandomSource& other) = delete;
    RandomSource& operator=(const RandomSource& other) = delete;

    // Fills `length` bytes. False when the source failed: the caller then sends nothing.
    virtual bool fill(uint8_t* out, std::size_t length) = 0;
};

// Encodes `message`, a protobuf message `fields` describes, canonically: fields in ascending
// number, once each, defaults omitted, a set message field written even when empty, which is
// what nanopb does. True with the length in `encoded_out`, which is 0 for an empty message;
// false when the encoding does not fit `capacity`.
bool encode_body(const pb_msgdesc_t* fields, const void* message, uint8_t* out,
                 std::size_t capacity, std::size_t& encoded_out);

// Decodes any valid encoding of the message `fields` describes into `message_out`. A bytes
// field longer than its admin.options bound, a wrong wire type or a truncated value fails.
bool decode_body(const pb_msgdesc_t* fields, const uint8_t* body, std::size_t length,
                 void* message_out);

// Seals an answer to a request this target opened: the request's purpose, direction
// target -> Console, `kind`, the target's own IDs and a fresh nonce from `random`. `message`
// is encoded into `scratch`, at least MAX_BODY_BYTES. False, with the answer NONE, when the
// body does not encode or the nonce draw fails.
bool seal_answer(const crypto::AeadKey& key, Purpose purpose, uint8_t kind, const Id& project_id,
                 const Id& target_id, const pb_msgdesc_t* fields, const void* message,
                 RandomSource& random, uint8_t* scratch, const Outcome& outcome,
                 Answer& answer_out);

// Constant-time equality of a received bytes field with a known 16-byte value. A field of any
// other length is unequal, never padded.
bool equals_id(const uint8_t* field, std::size_t field_length, const uint8_t* expected);

// True when every byte is zero.
bool is_all_zero(const uint8_t* data, std::size_t length);

}  // namespace e2e_envelope
}  // namespace obduck
