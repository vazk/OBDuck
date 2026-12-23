#pragma once

// The Hub's CAN operating modes - docs/15-can-modes.md, and PROJECT.md invariant 5.
//
// What this component can and cannot enforce matters more than the mechanism, so it is
// stated here as well as in the specification:
//
//   * Mode 0 versus modes 1 and 2 is enforced ELECTRICALLY, by the `TX_ENABLE` OR gate on
//     the transceiver's TXD line. Nothing in this file is that gate. What is here refuses to
//     ENTER a transmitting mode while the gate reads disabled, and falls back to mode 0 when
//     it becomes disabled, so the firmware's state agrees with the hardware's. A firmware bug
//     here cannot make a muted node transmit; that is the point of the gate being hardware.
//   * Mode 1 versus mode 2 is FIRMWARE POLICY, and only firmware policy. No gate can tell a
//     diagnostic request from any other frame. `transmit_permitted()` is that policy.
//   * Mode 3, programming, does not exist in MVP (rollout/MVP.md). It has no enumerator, so
//     no code path can name it, and the wire value 3 decodes to "refused".
//
// Mode 0 is the power-on default, always. A `ModeLadder` is constructed in mode 0 and has no
// constructor that starts anywhere else.

#include "obduck/can/frame.hpp"

#include <cstdint>

namespace obduck {
namespace can {

// Values match `CanMode` in schema/control.proto, so the product protocol's GetCanMode and
// SetCanMode carry them unchanged.
enum class Mode : uint8_t {
    LISTEN_ONLY = 0,
    DIAGNOSTIC = 1,
    UNRESTRICTED = 2
};

const char* mode_name(Mode mode);

// Decodes a `CanMode` wire value. False for programming (3) and for anything unknown: MVP
// refuses both, explicitly, rather than mapping them to a nearby mode.
bool mode_from_wire_value(uint32_t value, Mode& mode_out);

// What the hardware and the provisioned policy currently allow. Read fresh each time; the
// gate is a physical switch and can change at any moment.
struct Gates {
    // The `TX_ENABLE` gate is fitted and its sense input reads enabled. A board with no gate
    // fitted always reports false.
    bool tx_gate_enabled = false;
    // The active profile permits unrestricted transmit (docs/17-mvp-usb-protocol.md
    // "Local-only safety surfaces"). Mode 2 needs this as well as the gate.
    bool unrestricted_permitted = false;
};

enum class ModeChange : uint8_t {
    CHANGED = 0,
    // Already in the requested mode. Not an error: SetCanMode is idempotent by domain state
    // (D-064).
    UNCHANGED = 1,
    // Modes 1 and 2 need the physical TX gate enabled.
    REFUSED_TX_GATE_DISABLED = 2,
    // Mode 2 needs the unrestricted-transmit policy as well.
    REFUSED_UNRESTRICTED_NOT_PERMITTED = 3
};

const char* mode_change_name(ModeChange change);

class ModeLadder {
public:
    ModeLadder() = default;

    Mode mode() const {
        return mode_;
    }

    // Mode 0 is always allowed. A refused request leaves the mode where it was.
    ModeChange request(Mode requested, const Gates& gates);

    // Call whenever the gates are read. Returns true when the mode fell back to mode 0
    // because the current mode is no longer allowed: the gate was switched off, or the
    // unrestricted policy went away.
    bool reconcile(const Gates& gates);

private:
    Mode mode_ = Mode::LISTEN_ONLY;
};

// Whether the controller must run in listen-only for this mode. Mode 0 sends nothing, not
// even ACK bits (docs/15-can-modes.md).
bool mode_requires_listen_only(Mode mode);

// The docs/15-can-modes.md diagnostic allowlist: 0x7DF, 0x7E0 to 0x7E7, 0x18DB33F1 and
// 0x18DAxxF1. ISO-TP flow control from the tester goes to the same request IDs, so it is
// covered without a separate rule.
bool is_diagnostic_request_id(uint32_t id, bool extended);

// The firmware transmit policy for a mode. Mode 0: nothing. Mode 1: data frames to a
// diagnostic request ID. Mode 2: any valid frame.
bool transmit_permitted(Mode mode, const Frame& frame);

}  // namespace can
}  // namespace obduck
