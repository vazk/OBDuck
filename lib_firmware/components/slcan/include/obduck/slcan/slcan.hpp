#pragma once

// LAWICEL SLCAN on the Hub's raw-CAN USB interface - D-038, docs/03-hardware.md and
// rollout/MVP-PLAN.md step 1.
//
// A `Session` turns the bytes a CAN tool sends into calls on `can::Bus`, and received frames
// into the lines the tool expects. It never touches the controller directly, so SLCAN
// transmit is governed by the Hub's CAN mode and TX gate exactly as every other transmit is
// (docs/17-mvp-usb-protocol.md "Local-only safety surfaces"). SLCAN cannot change the CAN
// mode: that is SetCanMode, on the product interface only.
//
// SLCAN is never wrapped in COBS and the product protocol is never carried here (D-038).
//
// The command surface, and what each answers:
//
//   Sn     bitrate S0 to S8, channel closed       CR, or BELL
//   O      open; listen-only if the mode is 0     CR, or BELL
//   L      open listen-only                       CR, or BELL
//   C      close                                  CR
//   tiiildd..  standard data frame                z CR, or BELL
//   Tiiiiiiiildd..  extended data frame           Z CR, or BELL
//   riiil / Riiiiiiiil  remote frames             z CR / Z CR, or BELL
//   F      status flags, channel open             Fhh CR, or BELL
//   V      version                                Vhhss CR
//   N      serial number                          Nhhhh CR
//   Zn     receive timestamps off (0) or on (1)   CR, or BELL
//
// Everything else - `s` custom bit timing, `M`/`m` acceptance filters, polling, auto-start -
// answers BELL. An acceptance filter that was acknowledged and then ignored would tell the
// tool something false about what it is receiving.
//
// `O` in mode 0 opens a receiving channel rather than failing, because the common tools send
// `O` and give up on a refusal. Its transmit commands are then refused, one by one, with
// BELL. That refusal is the truth about the mode, delivered where the tool can see it.
//
// Not thread-safe. The caller serialises `receive_bytes()` and `deliver_frame()`.

#include "obduck/can/bus.hpp"
#include "obduck/can/frame.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace slcan {

// The longest command: `T` + 8 ID digits + DLC + 16 data digits. The CR is not counted.
constexpr std::size_t MAX_COMMAND_BYTES = 26;

// The longest line the session writes: the longest frame plus a 4-digit timestamp and CR.
constexpr std::size_t MAX_LINE_BYTES = 31;

constexpr uint8_t SLCAN_CR = 0x0D;
constexpr uint8_t SLCAN_BELL = 0x07;

// LAWICEL timestamps count milliseconds and wrap at 60000.
constexpr uint32_t TIMESTAMP_WRAP_MS = 60000;

// Status flag bits for `F`, as LAWICEL defines them. Bits 0, 1 and 6 are never set here: the
// controller does not report them separately from the conditions below.
constexpr uint8_t STATUS_ERROR_WARNING = 0x04;
constexpr uint8_t STATUS_DATA_OVERRUN = 0x08;
constexpr uint8_t STATUS_ERROR_PASSIVE = 0x20;
constexpr uint8_t STATUS_BUS_ERROR = 0x80;

// Called with each complete response or frame line.
using WriteHandler = void (*)(void* context, const uint8_t* bytes, std::size_t length);

struct Identity {
    uint8_t hardware_version = 0x01;
    uint8_t software_version = 0x01;
    uint16_t serial_number = 0;
};

class Session {
public:
    Session(can::Bus& bus, const Identity& identity, WriteHandler write, void* write_context);

    Session(const Session& other) = delete;
    Session& operator=(const Session& other) = delete;

    // Bytes from the tool. Any split is fine: a command may arrive across several calls.
    // A line longer than MAX_COMMAND_BYTES is discarded up to its CR and answered with BELL.
    void receive_bytes(const uint8_t* bytes, std::size_t length);

    // A frame the controller received. Written to the tool only while the channel is open.
    // `timestamp_ms` is any millisecond counter; it is reduced modulo TIMESTAMP_WRAP_MS.
    void deliver_frame(const can::Frame& frame, uint32_t timestamp_ms);

    // The receive path lost frames before they reached deliver_frame(). Sets the data overrun
    // flag, which stays set until `F` reads it.
    void note_receive_overrun();

    bool timestamps_enabled() const {
        return timestamps_enabled_;
    }

    uint32_t refused_transmit_count() const {
        return refused_transmit_count_;
    }

private:
    void execute(const uint8_t* command, std::size_t length);
    void execute_transmit(const uint8_t* command, std::size_t length);
    void write_bell();
    void write_cr();
    void write_line(const uint8_t* bytes, std::size_t length);

    can::Bus& bus_;
    Identity identity_;
    WriteHandler write_;
    void* write_context_;
    uint8_t command_[MAX_COMMAND_BYTES] = {};
    std::size_t command_length_ = 0;
    bool discarding_ = false;
    bool timestamps_enabled_ = false;
    bool overrun_pending_ = false;
    uint32_t refused_transmit_count_ = 0;
};

// Formats one received frame as a LAWICEL line, CR included. Returns the length written,
// or 0 for an invalid frame. `out` must hold MAX_LINE_BYTES.
std::size_t format_frame(const can::Frame& frame, bool with_timestamp, uint32_t timestamp_ms,
                         uint8_t* out);

}  // namespace slcan
}  // namespace obduck
