#pragma once

// Device C's side of the V1 provisioning bootstrap: one provisioning window, from the gesture
// to the sealed session's end (D-096).
//
// Normative: docs/14-wire-format.md § "V1 provisioning bootstrap - frozen", subsection
// "Session rules", and docs/16-v1-wireless-provisioning.md. Vector class 12's scenarios drive
// this object frame by frame.
//
// The rules it holds, in the order a frame meets them:
//
//   1. A frame whose first byte is not 0xA8 is dropped silently; so is a malformed one, one of
//      another major, and one of another session_id. After PAKE_CONFIRM a frame from any MAC
//      but the one that completed the PAKE is dropped. After the third failed proof, after
//      expiry and after cancel every frame is dropped.
//   2. The window runs 120 s from open_window() to PAKE_CONFIRM, then the transaction 300 s.
//      A frame at or after the limit is dropped, and C erases the SRP state, the keys and the
//      session_id.
//   3. Fragments are reassembled one message at a time. A complete message of a kind no
//      request has is ignored.
//   4. Lockstep. C keeps the last answered seq L and that answer's exact bytes. seq L is
//      answered by resending them and nothing runs; L + 1 is processed; every other seq is
//      dropped. A request dropped, ignored or rate-limited, and a SEALED request that fails
//      authentication, leaves L where it was.
//   5. PAKE_START: BAD_STATE after PAKE_CONFIRM; dropped when two PAKE_STARTs were acted on in
//      the last 1000 ms; otherwise the previous attempt is discarded and the answer is
//      UNSUPPORTED_SUITE, BAD_PUBLIC_VALUE or PAKE_CHALLENGE from a fresh b.
//   6. PAKE_PROOF: BAD_STATE after PAKE_CONFIRM or with no attempt open; otherwise the attempt
//      ends, with PAKE_CONFIRM, WRONG_PROOF, or LOCKED_OUT at the third failure.
//   7. SEALED: BAD_STATE before PAKE_CONFIRM; otherwise opened under k_c2d, and its inner
//      message answered under k_d2c: ERROR 2 for an empty one, ERROR 1 for an inner type C does
//      not serve, and the InnerHandler's answer for a product record or an envelope.
//
// What this object does not decide, because the documents leave it to other layers: which
// product records C serves over the radio and the provisioning transaction itself (docs/17,
// through the InnerHandler), the delay before a new window after a lockout (docs/16), and the
// screen. The caller owns the clock: every time is milliseconds on C's monotonic clock.
//
// Nothing here allocates except esp_srp.c's big numbers during an attempt. The object is about
// 10 KB; give it static storage, not a task's stack.

#include "obduck/bootstrap/frame.hpp"
#include "obduck/bootstrap/record.hpp"

#include "obduck/link/link.hpp"
#include "obduck/srp6a/srp_server.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bootstrap {

constexpr uint64_t WINDOW_MS = 120000;
constexpr uint64_t TRANSACTION_MS = 300000;
constexpr uint64_t DISCOVERY_PERIOD_MS = 500;
constexpr uint64_t PAKE_START_RATE_WINDOW_MS = 1000;
constexpr std::size_t PAKE_STARTS_PER_RATE_WINDOW = 2;

// Where C's frames go: the radio, unencrypted ESP-NOW on the commissioning channel.
class FrameSink {
public:
    virtual ~FrameSink() = default;
    virtual void send_frame(const link::Address& to, const uint8_t* frame, std::size_t length) = 0;
};

// The sealed session's product records and envelopes. `request` is one inner message,
// inner_type first, at least one byte, of type PRODUCT_RECORD or E2E_ENVELOPE. The handler
// writes its answer, inner_type first, into `response` and returns its length; 0 means it has
// no answer, and the request is then dropped without advancing L.
class InnerHandler {
public:
    virtual ~InnerHandler() = default;
    virtual std::size_t handle_inner(const uint8_t* request, std::size_t request_length,
                                     uint8_t* response, std::size_t capacity) = 0;
};

// What one window starts from. The session_id, code and salt are drawn by the caller from the
// CSPRNG (srp6a::draw_code() for the code); a test supplies them.
struct WindowConfig {
    SessionId session_id = {};
    char code[srp6a::CODE_DIGITS] = {};
    uint8_t salt[SALT_BYTES] = {};
    Discovery discovery;  // suite, role, capabilities and hw_rev; seconds_left is computed
};

enum class DeviceState : uint8_t {
    CLOSED = 0,       // no window: never opened, cancelled, expired
    WINDOW_OPEN = 1,  // DISCOVERY runs; any MAC may start an attempt
    CONFIRMED = 2,    // PAKE complete; sealed records from the confirming MAC only
    LOCKED_OUT = 3    // the third proof failed; every frame is dropped
};

const char* device_state_name(DeviceState state);

class BootstrapDevice {
public:
    explicit BootstrapDevice(InnerHandler& handler) : handler_(handler) {
    }

    ~BootstrapDevice();

    BootstrapDevice(const BootstrapDevice& other) = delete;
    BootstrapDevice& operator=(const BootstrapDevice& other) = delete;

    // The gesture. Erases any earlier window first. False for an all-zero session_id, a
    // DISCOVERY that does not encode, or a verifier that could not be computed; the device
    // is then CLOSED.
    bool open_window(const WindowConfig& config, uint64_t now_ms);

    // The short press, or the end of the transaction: erases the code's verifier, the SRP
    // state, the keys, the cached answer and the session_id.
    void cancel();

    // One received frame, `from` taken from the radio's receive metadata.
    void receive(const uint8_t* frame, std::size_t length, const link::Address& from,
                 uint64_t now_ms, FrameSink& sink);

    // The timers, and DISCOVERY every 500 ms while the window is open, broadcast.
    void poll(uint64_t now_ms, FrameSink& sink);

    DeviceState state() const {
        return state_;
    }

    bool has_session_keys() const {
        return state_ == DeviceState::CONFIRMED;
    }

    uint8_t failed_proofs() const {
        return failed_proofs_;
    }

    uint16_t last_answered_seq() const {
        return last_seq_;
    }

private:
    void close();
    bool expired(uint64_t now_ms) const;
    void answer(Kind kind, uint16_t seq, const uint8_t* message, std::size_t length,
                const link::Address& to, FrameSink& sink);
    void send_answer(const link::Address& to, FrameSink& sink);
    void reject(RejectReason reason, uint16_t seq, const link::Address& to, FrameSink& sink);
    void handle_start(uint16_t seq, const link::Address& from, uint64_t now_ms, FrameSink& sink);
    void handle_proof(uint16_t seq, const link::Address& from, uint64_t now_ms, FrameSink& sink);
    void handle_sealed(uint16_t seq, const link::Address& from, FrameSink& sink);

    InnerHandler& handler_;
    srp6a::SrpServer srp_;

    DeviceState state_ = DeviceState::CLOSED;
    SessionId session_id_ = {};
    Discovery discovery_;
    uint64_t window_deadline_ms_ = 0;
    uint64_t transaction_deadline_ms_ = 0;
    uint64_t next_discovery_ms_ = 0;
    uint64_t start_times_ms_[PAKE_STARTS_PER_RATE_WINDOW] = {};
    std::size_t starts_recorded_ = 0;
    uint8_t failed_proofs_ = 0;
    link::Address confirmed_mac_ = {};

    // The open attempt's public values, kept for the transcript.
    uint8_t a_[GROUP_BYTES] = {};
    uint8_t b_[GROUP_BYTES] = {};

    SessionKeys keys_;

    // The lockstep: L and the exact answer to it.
    uint16_t last_seq_ = 0;
    Kind answer_kind_ = Kind::PAKE_REJECT;
    std::size_t answer_length_ = 0;
    uint8_t answer_[MAX_MESSAGE_BYTES] = {};

    Reassembler reassembler_;
    uint8_t inner_[MAX_INNER_BYTES] = {};
    uint8_t response_inner_[MAX_MESSAGE_BYTES] = {};  // an answer's inner message, then its seal
};

}  // namespace bootstrap
}  // namespace obduck
