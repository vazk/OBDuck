#pragma once

// The Hub's one CAN channel: the mode ladder, the channel's open state, and the controller
// underneath, kept consistent with each other.
//
// `Controller` is the hardware seam, in the same way `link::Link` is for radio. The device
// build implements it on the ESP32-S3 TWAI peripheral (component `can_twai`); host tests
// implement it with a fake that records what it was told. Everything above it - SLCAN, and
// later the diagnostic poller and the product protocol's SetCanMode - goes through `Bus`, so
// no caller can reach the controller around the mode policy.
//
// Two separate questions decide whether the controller runs listen-only:
//
//   * the CAN MODE, which is Hub-wide safety state. Mode 0 forces listen-only.
//   * the CHANNEL, which a tool opens. SLCAN `L` asks for listen-only in any mode.
//
// The controller is listen-only when either says so. A tool that opens with SLCAN `O` in
// mode 0 gets a receiving channel and a transmit refusal, not a transmitting one.
//
// Not thread-safe. The caller serialises access.

#include "obduck/can/frame.hpp"
#include "obduck/can/mode.hpp"

#include <cstdint>

namespace obduck {
namespace can {

enum class ControllerTransmit : uint8_t {
    QUEUED = 0,
    QUEUE_FULL = 1,
    FAULT = 2
};

// The controller's error state as CAN defines it.
struct ControllerStatus {
    bool error_warning = false;
    bool error_passive = false;
    bool bus_off = false;
};

class Controller {
public:
    Controller() = default;
    virtual ~Controller() = default;

    Controller(const Controller& other) = delete;
    Controller& operator=(const Controller& other) = delete;

    // Starts receiving at `bitrate`. With `listen_only` the controller must not drive the
    // bus at all - no frames, no ACK bits, no error frames. Returns false when the hardware
    // refused; the controller is then stopped.
    virtual bool start(Bitrate bitrate, bool listen_only) = 0;

    // Stops the controller. Safe to call when already stopped.
    virtual void stop() = 0;

    // Queues one frame. Called only while started and not listen-only; `Bus` guarantees it.
    virtual ControllerTransmit transmit(const Frame& frame) = 0;

    virtual ControllerStatus status() const = 0;
};

enum class OpenResult : uint8_t {
    OPENED = 0,
    ALREADY_OPEN = 1,
    NO_BITRATE = 2,
    CONTROLLER_FAULT = 3
};

enum class TransmitResult : uint8_t {
    QUEUED = 0,
    CHANNEL_CLOSED = 1,
    // The channel or the mode is listen-only.
    LISTEN_ONLY = 2,
    // The mode's firmware policy refuses this frame: a non-diagnostic ID in mode 1.
    NOT_PERMITTED_IN_MODE = 3,
    INVALID_FRAME = 4,
    QUEUE_FULL = 5,
    CONTROLLER_FAULT = 6
};

const char* transmit_result_name(TransmitResult result);

class Bus {
public:
    explicit Bus(Controller& controller) : controller_(controller) {
    }

    Bus(const Bus& other) = delete;
    Bus& operator=(const Bus& other) = delete;

    Mode mode() const {
        return ladder_.mode();
    }

    // Changes the CAN mode. When the channel is open and the controller's listen-only state
    // has to change, the controller is restarted. If that restart fails the channel is
    // closed, and a request for mode 0 still succeeds: mode 0 never depends on the
    // controller cooperating.
    ModeChange request_mode(Mode requested, const Gates& gates);

    // Applies freshly read gates. Returns true when the mode fell back to mode 0.
    bool reconcile_gates(const Gates& gates);

    // Only while the channel is closed. False when open.
    bool set_bitrate(Bitrate bitrate);

    bool has_bitrate() const {
        return has_bitrate_;
    }

    Bitrate bitrate() const {
        return bitrate_;
    }

    OpenResult open(bool listen_only_requested);
    void close();

    bool is_open() const {
        return open_;
    }

    // The controller's actual listen-only state while open.
    bool is_listen_only() const {
        return open_ && controller_listen_only_;
    }

    TransmitResult transmit(const Frame& frame);

    ControllerStatus controller_status() const {
        return controller_.status();
    }

private:
    bool effective_listen_only() const;
    void apply_mode_to_open_channel();

    Controller& controller_;
    ModeLadder ladder_;
    bool has_bitrate_ = false;
    Bitrate bitrate_ = Bitrate::KBIT_500;
    bool open_ = false;
    bool channel_listen_only_ = false;
    bool controller_listen_only_ = true;
};

}  // namespace can
}  // namespace obduck
