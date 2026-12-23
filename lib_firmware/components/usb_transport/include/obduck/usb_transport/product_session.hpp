#pragma once

// One Console connection to the product protocol over a plain byte stream.
//
// usb_protocol knows records and owns the dispatcher; this component knows that those records
// arrive as a byte stream cut at arbitrary places by USB and transmit queues, and that the
// stream comes and goes with the Console's port. Nothing here knows what a USB interface is,
// which is why the Gauge can adopt this before its board's USB wiring is settled: all it needs
// to supply is a ByteOutput and calls to receive() and set_connected().
//
// Three properties this class exists to guarantee:
//
//   1. Bytes become records regardless of how they were chunked. A record split across two
//      reads, or garbage ahead of a record, is the RecordReceiver's job; this feeds it the
//      stream and dispatches what comes out.
//   2. A reply is whole or absent. ByteOutput::queue() is all-or-nothing, so a reply that does
//      not fit the transmit queue is held and retried by service(), never split.
//   3. docs/17-mvp-usb-protocol.md transaction step 6: "If reboot is required, it occurs only
//      after the commit response has entered the USB transmit queue." restart_due() turns true
//      only once the response to a CommitProvision that activated a configuration has been
//      accepted by queue().
//
// One decision the documents do not make: if the Console vanishes while a commit response is
// still waiting for room in the queue, nothing can ever deliver it. The restart then proceeds
// anyway, because the commit is durable and a reconnecting Hello proves the revision
// (transaction step 6), and otherwise the device would run its previous configuration until
// someone happens to power-cycle it.
//
// Threading: every method is called from one task. A device's pump task owns the session.
// Telemetry events are produced on another task through the dispatcher's TelemetryPublisher,
// which is single-producer, single-consumer and lock-free; service() is its consumer.

#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/framing.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace usb_transport {

// Where response bytes go. A device implements it over a TinyUSB CDC interface, a host test
// over memory, the simulator over a pseudo-terminal.
class ByteOutput {
public:
    virtual ~ByteOutput() = default;
    // Queues all `length` bytes or none of them. False when the queue cannot take them now.
    // "Queued" is the event transaction step 6 turns on, so an implementation must not report
    // true for bytes it might still discard.
    virtual bool queue(const uint8_t* bytes, std::size_t length) = 0;
    // Pushes queued bytes towards the host.
    virtual void flush() = 0;
};

class ProductSession {
public:
    ProductSession(usb_protocol::Dispatcher& dispatcher, ByteOutput& output);

    // Bytes from the Console, cut anywhere. Handles every complete record they finish.
    void receive(const uint8_t* bytes, std::size_t length);

    // The Console's port changed state, DTR on USB. Either edge ends the connection: the
    // reassembly buffer and the dispatcher's negotiation gate and idempotency cache reset,
    // while staging deliberately persists (docs/17: provisioning transaction IDs provide
    // persistence across reconnects).
    void set_connected(bool connected);

    // Periodic work: retries a reply still waiting for queue space, then sends the newest
    // telemetry event to a subscribed Console. An event goes only when no reply is waiting,
    // so replies keep their order, and one the queue cannot take is dropped.
    void service();

    // True once the device may restart: the commit response entered the transmit queue, or
    // the connection that would have received it is gone.
    bool restart_due() const {
        return restart_due_;
    }

    bool holding_reply() const {
        return held_length_ != 0;
    }

    // Replies abandoned because a later one displaced them while the queue was stuck.
    uint32_t dropped_replies() const {
        return dropped_replies_;
    }

    // Telemetry events the transmit queue had no room for. Dropped, never held: the next one
    // is current state (docs/17 § Live telemetry and commands).
    uint32_t dropped_events() const {
        return dropped_events_;
    }

private:
    void dispatch(const usb_protocol::ReceiveOutcome& outcome);
    void transmit(const usb_protocol::Dispatcher::Reply& reply);
    void hold(const usb_protocol::Dispatcher::Reply& reply);
    void send_pending_event();

    usb_protocol::Dispatcher& dispatcher_;
    ByteOutput& output_;
    usb_protocol::RecordReceiver receiver_;
    usb_protocol::PeerContext peer_;

    uint8_t held_[usb_protocol::MAX_WIRE_RECORD_SIZE] = {};
    uint8_t event_[usb_protocol::MAX_WIRE_RECORD_SIZE] = {};
    std::size_t held_length_ = 0;
    bool held_activation_ = false;
    bool restart_due_ = false;
    uint32_t dropped_replies_ = 0;
    uint32_t dropped_events_ = 0;
};

}  // namespace usb_transport
}  // namespace obduck
