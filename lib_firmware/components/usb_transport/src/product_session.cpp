// The product protocol as a session over a byte stream. See product_session.hpp for the
// three properties this exists to guarantee.

#include "obduck/usb_transport/product_session.hpp"

#include <cstring>

namespace obduck {
namespace usb_transport {

using usb_protocol::Dispatcher;
using usb_protocol::PeerRole;
using usb_protocol::ReceiveOutcome;
using usb_protocol::ReceiveStatus;

ProductSession::ProductSession(Dispatcher& dispatcher, ByteOutput& output)
    : dispatcher_(dispatcher), output_(output) {
    // MVP Console authority is physical USB possession (docs/17 § scope), so whatever is on
    // the other end of this cable is the Console. Authority is decided in the dispatcher.
    peer_.role = PeerRole::CONSOLE;
    peer_.transport_authenticated = true;
}

void ProductSession::receive(const uint8_t* bytes, std::size_t length) {
    bool handled_a_record = false;
    for (std::size_t index = 0; index < length; index = index + 1) {
        const ReceiveOutcome outcome = receiver_.push(bytes[index]);
        if (outcome.status == ReceiveStatus::NEED_MORE) {
            continue;
        }
        dispatch(outcome);
        handled_a_record = true;
    }
    if (handled_a_record) {
        output_.flush();
    }
}

void ProductSession::dispatch(const ReceiveOutcome& outcome) {
    // The dispatcher decides what answers exist, including the one discarded record that gets
    // a reply - a Hello under an unsupported major. Anything else comes back empty.
    const Dispatcher::Reply reply = dispatcher_.handle(outcome, peer_);
    if (reply.has_record) {
        transmit(reply);
    }
}

void ProductSession::transmit(const Dispatcher::Reply& reply) {
    // A held reply goes first, because replies must not arrive out of order.
    if (held_length_ != 0) {
        service();
    }
    if (held_length_ != 0) {
        // The queue is stuck and one reply must give way. An activation response is never
        // displaced: losing it would leave transaction step 6 with nothing to wait for. An
        // ordinary reply is, because the Console will time out and retry it anyway.
        dropped_replies_ = dropped_replies_ + 1;
        if (held_activation_) {
            return;
        }
        held_length_ = 0;
    }
    if (output_.queue(reply.record, reply.record_length)) {
        if (reply.configuration_activated) {
            restart_due_ = true;
        }
        return;
    }
    hold(reply);
}

void ProductSession::hold(const Dispatcher::Reply& reply) {
    if (reply.record_length > usb_protocol::MAX_WIRE_RECORD_SIZE) {
        return;  // cannot happen for a record the dispatcher built
    }
    std::memcpy(held_, reply.record, reply.record_length);
    held_length_ = reply.record_length;
    held_activation_ = reply.configuration_activated;
}

void ProductSession::service() {
    if (held_length_ != 0) {
        if (!output_.queue(held_, held_length_)) {
            return;
        }
        if (held_activation_) {
            restart_due_ = true;
        }
        held_length_ = 0;
        held_activation_ = false;
        output_.flush();
    }
    send_pending_event();
}

void ProductSession::send_pending_event() {
    // Takes the event whether or not it can be sent: a late one is worse than none.
    const std::size_t length = dispatcher_.build_telemetry_event_record(event_, sizeof(event_));
    if (length == 0) {
        return;
    }
    if (!output_.queue(event_, length)) {
        dropped_events_ = dropped_events_ + 1;
        return;
    }
    output_.flush();
}

void ProductSession::set_connected(bool connected) {
    (void)connected;  // both edges mean the same thing: the old connection is over
    receiver_.reset();
    dispatcher_.connection_reset();
    if (held_length_ != 0) {
        // Whatever was waiting can no longer reach anyone. If it was the response to an
        // activation the restart still happens; see product_session.hpp.
        if (held_activation_) {
            restart_due_ = true;
        }
        held_length_ = 0;
        held_activation_ = false;
    }
}

}  // namespace usb_transport
}  // namespace obduck
