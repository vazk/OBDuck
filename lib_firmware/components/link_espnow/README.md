# `link_espnow` — device only

`link::Link` over ESP-IDF's own `esp_now` API (D-073). The only firmware layer that knows ESP-NOW
exists (invariant 9): it moves opaque bytes between MAC addresses and reports what the radio
said about them. It parses nothing, chooses no key and retransmits nothing.

| | |
|---|---|
| Wi-Fi | Station mode with no association, configuration in RAM, power save off, one fixed channel |
| Peers | The broadcast peer at start; unicast peers by `add_peer()`, each with an optional 16-byte native LMK |
| PMK | `Config::pmk`, set at every start by both links. It defaults to `ESPNOW_PMK`, the public constant of D-076 (`OBDuck-PMK-v1` and three zero bytes); only test equipment sets another value, at start or later with `EspNowLink::set_pmk()`, after which it re-adds its peers |
| Receive | The ESP-IDF 5.5 receive-info callback copies the frame, its source MAC, RSSI and noise floor and an `esp_timer` timestamp into a receive lane, under a short critical section, and returns. Lanes and classifier come from `Config` (D-080; the images pass `radio_session::RECEIVE_LANES` and `lane_for`); without them, one FIFO lane of 16. Either a task this link creates in `start()` delivers each frame to the handler, or, with `own_delivery_task` false, the radio runner's task takes them and is woken by a notification. A full lane loses a frame and counts it, rather than blocking the Wi-Fi task |
| Send | `esp_now_send()`; a full driver queue is `QUEUE_FULL`. Each accepted frame is in flight until its send callback, which counts it done and, for unicast, a missing acknowledgement, and wakes the radio runner's task when there is one: the ctl transport sends its next frame only then (D-109) |
| Payload | ESP-NOW v1's 250 bytes, even where both ends speak v2 |
| Allocation | None after `start()`. The lanes and their storage are static; the delivery task and its 6 KB stack are allocated from internal RAM in `start()`, and only when `own_delivery_task` is true, so a link the radio runner drives reserves no stack. The Wi-Fi driver's own buffers are the application's sdkconfig; the protocol bench sets static TX buffers and traces what remains |

`EspNowReceiveLink` is the receive-only Bridge's (D-069): the same Wi-Fi arrangement with no
broadcast peer and no send callback, a `send()` that refuses every frame and counts it, and no
call to `esp_now_send` in its translation unit. An image that uses it alone links no transmit
path, which `tools/ci/build_firmware.sh` checks on `fw_bridge`. An image starts one ESP-NOW link
of either kind, never both: the callbacks carry no context.

The handler runs in the delivery task, and `current_rx_rssi()` and `current_rx_time_us()` say
what the radio reported about the frame being delivered. Without a delivery task they are never
set: a runner reads each frame's arrival time and RSSI from the `link::Received` it took.
ESP-NOW's callbacks carry no context pointer, so there is one `EspNowLink` per image.

There is no host build: nothing here is logic that `link_loopback` and `radio_session` do not
already test. `tools/ci/idf_compile_check` links it for esp32s3, and the protocol bench runs it.
