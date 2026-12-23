# `usb_transport` — the product protocol over a byte stream

`usb_protocol` knows records. This component knows that they arrive as a byte stream, cut at
arbitrary places by USB, and that the stream comes and goes with the Console's port.

`ProductSession` is host-testable and tested. It feeds the stream through `RecordReceiver`, hands
what comes out to the `Dispatcher`, keeps every reply whole (a reply that does not fit the
transmit queue is held and retried, never split), and honours `docs/17-mvp-usb-protocol.md`
transaction step 6: `restart_due()` turns true only once the commit response has entered the
queue, and never before. `service()` also sends the newest pending `TelemetryEvent` to a
subscribed Console, after any held reply so replies keep their order; an event the queue
cannot take is dropped and counted, never held, because the next one is current state.

The transport is a plain byte stream behind `ByteOutput`, so nothing here knows it is on USB.
`tinyusb_output.hpp` is the one-line TinyUSB implementation of that seam, included by the
application that owns the descriptors, because the Hub and the Gauge compose different CDC
interfaces. `ProductPump` (device only) is a FreeRTOS task and a stream buffer that hands USB
bytes to the session off the TinyUSB task, because a `CommitProvision` writes flash for
hundreds of milliseconds and must not stall the Hub's SLCAN interface.
