#include "obduck/can/mode.hpp"

namespace obduck {
namespace can {

namespace {

constexpr uint32_t OBD_FUNCTIONAL_REQUEST_ID = 0x7DF;
constexpr uint32_t OBD_PHYSICAL_REQUEST_ID_FIRST = 0x7E0;
constexpr uint32_t OBD_PHYSICAL_REQUEST_ID_LAST = 0x7E7;
constexpr uint32_t OBD_EXTENDED_FUNCTIONAL_REQUEST_ID = 0x18DB33F1;
// 0x18DAxxF1: physical request from tester F1 to target xx.
constexpr uint32_t OBD_EXTENDED_PHYSICAL_REQUEST_MASK = 0xFFFF00FF;
constexpr uint32_t OBD_EXTENDED_PHYSICAL_REQUEST_BASE = 0x18DA00F1;

bool mode_allowed(Mode mode, const Gates& gates) {
    switch (mode) {
        case Mode::LISTEN_ONLY:
            return true;
        case Mode::DIAGNOSTIC:
            return gates.tx_gate_enabled;
        case Mode::UNRESTRICTED:
            return gates.tx_gate_enabled && gates.unrestricted_permitted;
    }

    return false;
}

}  // namespace

const char* mode_name(Mode mode) {
    switch (mode) {
        case Mode::LISTEN_ONLY:
            return "LISTEN_ONLY";
        case Mode::DIAGNOSTIC:
            return "DIAGNOSTIC";
        case Mode::UNRESTRICTED:
            return "UNRESTRICTED";
    }

    return "UNRECOGNISED_MODE";
}

bool mode_from_wire_value(uint32_t value, Mode& mode_out) {
    switch (value) {
        case 0:
            mode_out = Mode::LISTEN_ONLY;
            return true;
        case 1:
            mode_out = Mode::DIAGNOSTIC;
            return true;
        case 2:
            mode_out = Mode::UNRESTRICTED;
            return true;
        default:
            return false;
    }
}

const char* mode_change_name(ModeChange change) {
    switch (change) {
        case ModeChange::CHANGED:
            return "CHANGED";
        case ModeChange::UNCHANGED:
            return "UNCHANGED";
        case ModeChange::REFUSED_TX_GATE_DISABLED:
            return "REFUSED_TX_GATE_DISABLED";
        case ModeChange::REFUSED_UNRESTRICTED_NOT_PERMITTED:
            return "REFUSED_UNRESTRICTED_NOT_PERMITTED";
    }

    return "UNRECOGNISED_MODE_CHANGE";
}

ModeChange ModeLadder::request(Mode requested, const Gates& gates) {
    if (requested != Mode::LISTEN_ONLY && !gates.tx_gate_enabled) {
        return ModeChange::REFUSED_TX_GATE_DISABLED;
    }
    if (requested == Mode::UNRESTRICTED && !gates.unrestricted_permitted) {
        return ModeChange::REFUSED_UNRESTRICTED_NOT_PERMITTED;
    }
    if (requested == mode_) {
        return ModeChange::UNCHANGED;
    }
    mode_ = requested;
    return ModeChange::CHANGED;
}

bool ModeLadder::reconcile(const Gates& gates) {
    if (mode_allowed(mode_, gates)) {
        return false;
    }
    mode_ = Mode::LISTEN_ONLY;
    return true;
}

bool mode_requires_listen_only(Mode mode) {
    return mode == Mode::LISTEN_ONLY;
}

bool is_diagnostic_request_id(uint32_t id, bool extended) {
    if (!extended) {
        return id == OBD_FUNCTIONAL_REQUEST_ID ||
               (id >= OBD_PHYSICAL_REQUEST_ID_FIRST && id <= OBD_PHYSICAL_REQUEST_ID_LAST);
    }
    return id == OBD_EXTENDED_FUNCTIONAL_REQUEST_ID ||
           (id & OBD_EXTENDED_PHYSICAL_REQUEST_MASK) == OBD_EXTENDED_PHYSICAL_REQUEST_BASE;
}

bool transmit_permitted(Mode mode, const Frame& frame) {
    if (!is_valid_frame(frame)) {
        return false;
    }
    switch (mode) {
        case Mode::LISTEN_ONLY:
            return false;
        case Mode::DIAGNOSTIC:
            return !frame.remote && is_diagnostic_request_id(frame.id, frame.extended);
        case Mode::UNRESTRICTED:
            return true;
    }

    return false;
}

}  // namespace can
}  // namespace obduck
