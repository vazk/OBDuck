# `can_twai` — `can::Controller` on the ESP32-S3 TWAI peripheral

**Device only.** This component has no host build and no host test, and that is why it holds
no policy: every decision about transmitting is made in [`can`](../can) and tested there.
What this component owns is what a laptop cannot check — pin routing, the
`esp_driver_twai` node lifetime, and the receive interrupt.

It uses the ESP-IDF 5.5 node API that
[`../../../docs/07-libraries.md`](../../../docs/07-libraries.md) prefers.

## The TX pin

The driver accepts a listen-only node with **no TX pin**. In listen-only this controller
uses that: the TWAI peripheral is not connected to the TX GPIO at all, and the pin is a plain
GPIO output driven HIGH, which is CAN recessive. The same happens on every stop, because the
driver's teardown leaves the pin floating.

That is defence in depth inside firmware, and **it is not the `TX_ENABLE` gate**. Firmware
taken over by a bug can still drive the pin low. Between reset and `app_main` nothing in
firmware holds the pin; a pull-up on the transceiver's TXD covers that window.

## Transmit buffers

The driver keeps a pointer to each queued frame until it is sent, so frames cannot live on
the caller's stack. The controller owns a pool of `TX_QUEUE_DEPTH + 2` slots, claimed on
transmit and released by the transmit-done interrupt or by `stop()`. Hardware retry is
bounded at three attempts, so an unacknowledged frame fails rather than repeating forever.

## Receive

The receive interrupt copies each frame, with a millisecond timestamp, into a FreeRTOS queue
the application owns. A full queue drops the frame and counts it; `take_dropped_count()`
reads and clears the count, and the Hub reports it to SLCAN as a data overrun.

## Not verified on hardware

Compiled for esp32s3; never run on a board at the time it was written. The first bench
session is what proves the pin parking and the receive path.
