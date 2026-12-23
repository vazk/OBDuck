# `link_espnow` — device only

`link::Link` over ESP-IDF's own `esp_now` API (D-073). The only firmware layer that knows ESP-NOW
exists (invariant 9): it moves opaque bytes between MAC addresses and reports what the radio
said about them. It parses nothing, chooses no key and retransmits nothing.

| | |
|---|---|
| Wi-Fi | Station mode with no association, configuration in RAM, power save off, one fixed channel |
| Peers | The broadcast peer at start; unicast peers by `add_peer()`, each with an optional 16-byte native LMK |
| PMK | `Config::pmk`, set at every start by both links. It defaults to `ESPNOW_PMK`, the public constant of D-076 (`OBDuck-PMK-v1` and three zero bytes); only test equipment sets another value |
| Receive | The ESP-IDF 5.5 receive-info callback copies the frame, its source MAC, RSSI and noise floor and an `esp_timer` timestamp into a static queue and returns; a static task delivers it to the handler. A full queue drops the frame and counts it, rather than blocking the Wi-Fi task |
| Send | `esp_now_send()`; a full driver queue is `QUEUE_FULL`. The send callback counts completions and, for unicast, missing acknowledgements |
| Payload | ESP-NOW v1's 250 bytes, even where both ends speak v2 |
| Allocation | None after `start()`: the queue, its storage and the delivery task's stack are static. The Wi-Fi driver's own buffers are the application's sdkconfig; the protocol bench sets static TX buffers and traces what remains |

`EspNowReceiveLink` is the receive-only Bridge's (D-069): the same Wi-Fi arrangement with no
broadcast peer and no send callback, a `send()` that refuses every frame and counts it, and no
call to `esp_now_send` in its translation unit. An image that uses it alone links no transmit
path, which `tools/ci/build_firmware.sh` checks on `fw_bridge`. An image starts one ESP-NOW link
of either kind, never both: the callbacks carry no context.

The handler runs in the delivery task, and `current_rx_rssi()` and `current_rx_time_us()` say
what the radio reported about the frame being delivered. ESP-NOW's callbacks carry no context
pointer, so there is one `EspNowLink` per image.

There is no host build: nothing here is logic that `link_loopback` and `radio_session` do not
already test. `tools/ci/idf_compile_check` links it for esp32s3, and the protocol bench runs it.
