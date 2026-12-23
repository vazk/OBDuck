#pragma once

// A `Controller` for host tests. It records every call, so a test can assert not only what
// the Bus returned but what it told the hardware - which is the part that matters when the
// claim is "the controller was never started in a transmitting state".
//
// Host build only. Exported by the `obduck_can_fake` interface target.

#include "obduck/can/bus.hpp"

#include <cstddef>
#include <vector>

namespace obduck {
namespace can {
namespace testing {

class FakeController : public Controller {
public:
    struct StartCall {
        Bitrate bitrate = Bitrate::KBIT_500;
        bool listen_only = true;
    };

    bool start(Bitrate bitrate, bool listen_only) override {
        // The TWAI peripheral is one controller: starting it again without a stop is a
        // second allocation the hardware refuses. Counted so the restart paths can be held
        // to stop-then-start.
        if (started) {
            start_while_started = start_while_started + 1;
        }
        StartCall call;
        call.bitrate = bitrate;
        call.listen_only = listen_only;
        start_calls.push_back(call);
        if (fail_next_start) {
            fail_next_start = false;
            started = false;
            return false;
        }
        started = true;
        listen_only_now = listen_only;
        return true;
    }

    void stop() override {
        stop_count = stop_count + 1;
        started = false;
    }

    ControllerTransmit transmit(const Frame& frame) override {
        // A transmit that reaches a stopped or listen-only controller is the defect these
        // tests exist to catch, so it is recorded rather than silently accepted.
        if (!started || listen_only_now) {
            transmit_while_muted = transmit_while_muted + 1;
        }
        transmitted.push_back(frame);
        return next_transmit;
    }

    ControllerStatus status() const override {
        return status_value;
    }

    std::vector<StartCall> start_calls;
    std::vector<Frame> transmitted;
    std::size_t stop_count = 0;
    std::size_t transmit_while_muted = 0;
    std::size_t start_while_started = 0;
    bool started = false;
    bool listen_only_now = true;
    bool fail_next_start = false;
    ControllerTransmit next_transmit = ControllerTransmit::QUEUED;
    ControllerStatus status_value;
};

}  // namespace testing
}  // namespace can
}  // namespace obduck
