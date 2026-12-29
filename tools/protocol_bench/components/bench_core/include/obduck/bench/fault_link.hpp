#pragma once

// Role A's transmit-side fault injection, as a Link wrapped around the real one.
//
// rollout/PROTOCOL-BENCH.md asks for deliberate packet loss, duplication, corruption, and
// stale epoch/counter injection on the radio. Each of those is done here, below the session,
// to frames the session has already protected - so the session is the unmodified product
// code path, and the faults are exactly what a receiver would see from a bad radio or an
// attacker replaying captured frames. None of them re-encrypts anything: every frame on the
// air is one the session sealed, under a nonce it issued once.
//
//   DROP       the Nth frame is not sent. Its counter was spent, so the receiver sees a
//              sequence gap - deliberate loss.
//   CORRUPT    the Nth frame has one byte flipped. The position walks through the frame, so
//              over a run the header, the ciphertext and the tag are all hit.
//   DUPLICATE  the Nth frame is sent twice.
//   REPLAY     on the Nth frame, the previous frame is sent again (a duplicate inside the
//              window) and so is one captured at least 80 frames earlier (below the window).
//   STALE      a frame captured before the epoch was advanced is sent again on every Nth
//              frame. The caller arms the capture, then restarts the sequencer.
//
// Another project's broadcast - the foreign-project test - needs a second key, not a fault
// on this link, so it is a second session in the firmware, sending through this same link.

#include "obduck/link/link.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bench {

enum class FaultMode : uint8_t { NONE = 0, DROP = 1, CORRUPT = 2, DUPLICATE = 3, REPLAY = 4, STALE = 5 };

const char* fault_mode_name(FaultMode mode);
bool fault_mode_from_name(const char* name, FaultMode& mode_out);

// How far back the below-window replay reaches. The window is 64 frames wide.
constexpr uint32_t REPLAY_DEPTH_FRAMES = 80;

struct FaultCounters {
    uint32_t frames = 0;
    uint32_t dropped = 0;
    uint32_t corrupted = 0;
    uint32_t duplicated = 0;
    uint32_t replayed_recent = 0;
    uint32_t replayed_old = 0;
    uint32_t stale_sent = 0;
};

class FaultLink final : public link::Link {
public:
    explicit FaultLink(link::Link& inner) : inner_(inner) {
    }

    // `every` is N: the fault applies to every Nth frame. Zero is treated as one.
    void set_mode(FaultMode mode, uint32_t every);

    FaultMode mode() const {
        return mode_;
    }

    uint32_t every() const {
        return every_;
    }

    // Keep the next frame sent as the stale-epoch frame. The caller then advances the
    // sequencer's epoch, and STALE mode replays the captured frame.
    void arm_stale_capture();

    bool has_stale_frame() const {
        return has_stale_;
    }

    const FaultCounters& counters() const {
        return counters_;
    }

    void reset_counters() {
        counters_ = FaultCounters();
    }

    const link::Address& local_address() const override {
        return inner_.local_address();
    }

    link::Status send(const link::Address& destination, const uint8_t* payload,
                      std::size_t length) override;

    void set_receive_handler(link::ReceiveHandler handler, void* context) override {
        inner_.set_receive_handler(handler, context);
    }

    std::size_t max_payload_bytes() const override {
        return inner_.max_payload_bytes();
    }

    // The radio's own count: a duplicated or replayed frame is in flight there too.
    uint32_t frames_in_flight() const override {
        return inner_.frames_in_flight();
    }

    void forget_frame_in_flight() override {
        inner_.forget_frame_in_flight();
    }

private:
    struct Stored {
        link::Address destination = {};
        std::size_t length = 0;
        uint8_t bytes[link::LINK_MAX_PAYLOAD_BYTES] = {};
    };

    static void store(Stored& slot, const link::Address& destination, const uint8_t* payload,
                      std::size_t length);
    link::Status resend(const Stored& slot);

    link::Link& inner_;
    FaultMode mode_ = FaultMode::NONE;
    uint32_t every_ = 1;
    FaultCounters counters_;

    Stored previous_;
    bool has_previous_ = false;
    Stored old_;
    bool has_old_ = false;
    uint32_t old_age_ = 0;

    bool stale_armed_ = false;
    Stored stale_;
    bool has_stale_ = false;

    uint8_t scratch_[link::LINK_MAX_PAYLOAD_BYTES] = {};
};

}  // namespace bench
}  // namespace obduck
