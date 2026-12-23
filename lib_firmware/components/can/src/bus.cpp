#include "obduck/can/bus.hpp"

namespace obduck {
namespace can {

const char* transmit_result_name(TransmitResult result) {
    switch (result) {
        case TransmitResult::QUEUED:
            return "QUEUED";
        case TransmitResult::CHANNEL_CLOSED:
            return "CHANNEL_CLOSED";
        case TransmitResult::LISTEN_ONLY:
            return "LISTEN_ONLY";
        case TransmitResult::NOT_PERMITTED_IN_MODE:
            return "NOT_PERMITTED_IN_MODE";
        case TransmitResult::INVALID_FRAME:
            return "INVALID_FRAME";
        case TransmitResult::QUEUE_FULL:
            return "QUEUE_FULL";
        case TransmitResult::CONTROLLER_FAULT:
            return "CONTROLLER_FAULT";
    }

    return "UNRECOGNISED_TRANSMIT_RESULT";
}

ModeChange Bus::request_mode(Mode requested, const Gates& gates) {
    const ModeChange change = ladder_.request(requested, gates);
    if (change == ModeChange::CHANGED) {
        apply_mode_to_open_channel();
    }
    return change;
}

bool Bus::reconcile_gates(const Gates& gates) {
    const bool fell_back = ladder_.reconcile(gates);
    if (fell_back) {
        apply_mode_to_open_channel();
    }
    return fell_back;
}

bool Bus::set_bitrate(Bitrate bitrate) {
    if (open_) {
        return false;
    }
    bitrate_ = bitrate;
    has_bitrate_ = true;
    return true;
}

OpenResult Bus::open(bool listen_only_requested) {
    if (open_) {
        return OpenResult::ALREADY_OPEN;
    }
    if (!has_bitrate_) {
        return OpenResult::NO_BITRATE;
    }
    channel_listen_only_ = listen_only_requested;
    const bool listen_only = effective_listen_only();
    if (!controller_.start(bitrate_, listen_only)) {
        controller_.stop();
        return OpenResult::CONTROLLER_FAULT;
    }
    controller_listen_only_ = listen_only;
    open_ = true;
    return OpenResult::OPENED;
}

void Bus::close() {
    controller_.stop();
    open_ = false;
    controller_listen_only_ = true;
}

TransmitResult Bus::transmit(const Frame& frame) {
    if (!open_) {
        return TransmitResult::CHANNEL_CLOSED;
    }
    if (!is_valid_frame(frame)) {
        return TransmitResult::INVALID_FRAME;
    }
    if (controller_listen_only_) {
        return TransmitResult::LISTEN_ONLY;
    }
    if (!transmit_permitted(ladder_.mode(), frame)) {
        return TransmitResult::NOT_PERMITTED_IN_MODE;
    }
    switch (controller_.transmit(frame)) {
        case ControllerTransmit::QUEUED:
            return TransmitResult::QUEUED;
        case ControllerTransmit::QUEUE_FULL:
            return TransmitResult::QUEUE_FULL;
        case ControllerTransmit::FAULT:
            return TransmitResult::CONTROLLER_FAULT;
    }

    return TransmitResult::CONTROLLER_FAULT;
}

bool Bus::effective_listen_only() const {
    return channel_listen_only_ || mode_requires_listen_only(ladder_.mode());
}

void Bus::apply_mode_to_open_channel() {
    if (!open_) {
        return;
    }
    const bool listen_only = effective_listen_only();
    if (listen_only == controller_listen_only_) {
        return;
    }
    // Stop first, whichever way the change goes. Going to listen-only, the controller is
    // silent from this line on even if the restart below fails.
    controller_.stop();
    controller_listen_only_ = true;
    if (!controller_.start(bitrate_, listen_only)) {
        controller_.stop();
        open_ = false;
        return;
    }
    controller_listen_only_ = listen_only;
}

}  // namespace can
}  // namespace obduck
