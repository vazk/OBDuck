# `lib_firmware` — shared ESP-IDF components

Everything the firmware targets share: `obd/`, `sigdict/`, `transport/`, `manager/`,
`secure/`, `logger/`, `ui/`, and the `link_*` implementations.

Two rules from [`../CLAUDE.md`](../CLAUDE.md) that shape what belongs here:

- **Protocol and transport code must build and run on the host** against `link_loopback`, with
  unit tests, and must pass the committed wire-format test vectors. Do not write protocol logic
  that can only be tested on hardware.
- **Nothing above the `link` layer knows which link it is running on** (invariant 9). That is
  what makes the stack testable on a laptop.

## Layout

```
CMakeLists.txt              host build root; lists every component explicitly
cmake/obduck_host.cmake     obduck_host_library() and obduck_add_host_test()
host/test_support/          the host test harness; never built for a target
components/<name>/          one directory per component
```

A component:

```
components/<name>/
    CMakeLists.txt                      both builds, one source list
    README.md                           what it is and what it must not depend on
    include/obduck/<name>/<name>.hpp    public headers, and only public headers
    src/<name>.cpp                      implementation
    test/<name>_test.cpp                host unit tests
```

## The five conventions

**1. One CMakeLists.txt serves both builds.** It registers the component with ESP-IDF, then
returns; everything after the `return()` is the host build. The source list appears once, so
the two builds cannot drift:

```cmake
if(ESP_PLATFORM)
    idf_component_register(SRCS "src/thing.cpp" INCLUDE_DIRS "include" REQUIRES link)
    return()
endif()

obduck_host_library(obduck_thing src/thing.cpp)
target_link_libraries(obduck_thing PUBLIC obduck_link)

obduck_add_host_test(thing_test SOURCES test/thing_test.cpp LIBRARIES obduck_thing)
```

**2. Public headers live under `include/obduck/<component>/`.** Consumers write
`#include "obduck/link/link.hpp"`. Anything in `src/` is private and stays private —
`obduck_host_library()` only exports `include/`.

**3. One namespace per component, nested in `obduck`.** `obduck::link`,
`obduck::link_loopback`, and so on. Host target names are `obduck_<component>`; the ESP-IDF
component name is the directory name.

**4. A new component is added to [`CMakeLists.txt`](CMakeLists.txt) by hand.** There is no
glob. The line you add is the reminder that the component also needs host tests, because a
component with no host test is the thing `CLAUDE.md` forbids.

**5. Tests are named as statements.** `broadcast_reaches_every_other_endpoint_but_not_the_sender`,
not `test_broadcast_2`. A failing test name should be a sentence about what broke.

## The host test harness

`host/test_support/obduck_test.hpp` is a small dependency-free harness: `OBDUCK_TEST`,
`OBDUCK_CHECK`, `OBDUCK_CHECK_EQ`. It has no third-party dependency and needs no network at
configure time, so the host tests build offline from a clean checkout. Each executable takes
an optional substring filter as `argv[1]`. Swapping in GoogleTest or Catch2 later touches
only that header, `obduck_test_main.cpp`, and `cmake/obduck_host.cmake`.

Run it from the repository root:

```
make host-test
```

That configures `lib_firmware` into `build/host`, builds it, and runs CTest. CI runs the
same target on Linux and macOS.

## Components today

| Component | What it is |
|---|---|
| [`link`](components/link) | The link-layer interface. `Address`, `Frame`, `Status`, `Link`. Carries opaque bytes and nothing else. `LaneQueues`: received frames in lanes with their own depths and full-lane policies, filed by a classifier from above (D-080) |
| [`link_loopback`](components/link_loopback) | In-memory `Link` for host tests. Explicit delivery, so a test controls when frames cross the wire, and seeded, deterministic loss, duplication, corruption and reordering |
| [`link_espnow`](components/link_espnow) | **Device only.** `Link` over ESP-IDF's `esp_now` API (D-073): station mode, fixed channel, power save off, receive lanes (D-080), delivered by its own task or taken by the radio runner. `EspNowReceiveLink` is the receive-only Bridge's, with no transmit path at all |
| [`radio_session`](components/radio_session) | The frozen radio rules as one send path and one receive path over `Link`: key by plane and source, authentication, replay, RT and beacon decode, every refusal counted by reason. D-080's receive lanes and `lane_for()`; peers derived, installed and removed apart |
| [`ctl_transport`](components/ctl_transport) | The ctl fragment codec and stream state machine (D-074, D-077 to D-079): window, ACK and NACK, retransmission, deadlines, close codes, the transmit budget. Sends only from `poll()` |
| [`ctl_dispatch`](components/ctl_dispatch) | What a ctl request means: `CtlEnvelope` decode, the critical rule, exact field checks, Echo's token bucket, GetStatus through `CommandTarget`, every radio mutation refused `PERMISSION_DENIED` (D-048), and the client that checks an answer fits its request |
| [`radio_runner`](components/radio_runner) | The one task that owns the radio, in one order: received frames, RT, then ctl. And the peer install that keeps the session and the link's native table together |
| [`rt_publisher`](components/rt_publisher) | The Hub's step 4b RT from a simulated source: a dictionary's groups at their rates with their own ages, one group holdable stale, and the two beacons, over `radio_session`. Takes the dictionary as a `TopicPlan`, so the Hub links no display component |
| [`bridge_rx`](components/bridge_rx) | The receive-only Bridge's view of that RT (D-069): the dictionary bound by the Hub's beacon, per-group freshness through `gauge_ui`'s snapshot, the Hub's clock carried unchanged, and the Console's `TelemetryEvent`. No send path |
| [`hub_runtime`](components/hub_runtime) | The Hub's own RT as the Console's `TelemetryEvent` (D-081): an observer on the publisher that keeps each slot's newest value and each group's acquisition time, numbers groups as the dictionary does, and publishes at the subscribed rate without ever waiting. Takes the dictionary as a `TelemetryLayout`. And `HubCommands`, the Hub's domain behind `ExecuteCommand` (D-082) |
| [`epoch_store`](components/epoch_store) | The persisted transmit epoch over one durable cell: tri-state load, read-back after each store, forward only (D-045) |
| [`epoch_store_nvs`](components/epoch_store_nvs) | **Device only.** The epoch's cell as one NVS key |
| [`crypto`](components/crypto) | SHA-256, HMAC-SHA256, HKDF-SHA256 and ChaCha20-Poly1305 behind a thin interface with a selectable backend. D-057 selects `mbedtls` on both builds; `portable` stays selectable as the cross-check |
| [`pair_keys`](components/pair_keys) | D-044 pair-root derivation. Reproduces `pair_root_kdf_v1.json` exactly |
| [`srp6a`](components/srp6a) | ESP-IDF's SRP6a, the V1 PAKE (D-096), compiled on both builds from the byte-for-byte copy in `third_party/esp_srp`, its debug logging compiled out. Its test runs vector class 12's SRP known answers through `esp_srp.c` |
| [`e2e_envelope`](components/e2e_envelope) | V1's end-to-end envelope (D-097, D-098): the 52-byte header, seal and open, the checks before an envelope opens with their plain `CommandResult` refusals, the one-use challenge table, and the D-044-style key schedule. The Bridge links none of it |
| [`hub_admin`](components/hub_admin) | The Hub's end of vector class 10: keys from `project_admin_key`, `AdminChallenge`, the roster's pending record and its checks, and runtime commands through the result cache and the state-revision precondition. Its runner replays `admin_envelope_v1.json` |
| [`gauge_management`](components/gauge_management) | A Gauge's end of vector class 11: keys from `device_management_root`, `ManagementChallenge` bound to the Gauge's boot nonce, and `InstallManagerPeer` with its checks over a small model of the Gauge's configuration. Its runner replays `management_envelope_v1.json` |
| [`wire`](components/wire) | `NetHeader` and its version gate, nonce construction, the epoch/counter sequencer, replay windows, frame protect and open |
| [`beacon`](components/beacon) | D-046 plane `0x03` — both fixed bodies, receive verdicts, peer binding, cadence and rate limit |
| [`boot_identity`](components/boot_identity) | D-045 `boot_nonce` validation and the duplicate-result cache |
| [`usb_protocol`](components/usb_protocol) | The D-047 Console USB product protocol: COBS + CRC-16 framing, `UsbHeader`, ordered validation, dispatcher authority, and `ExecuteCommand` through `boot_identity::CommandTarget` (D-082) |
| [`usb_transport`](components/usb_transport) | The product protocol as a session over a byte stream: record reassembly, whole-reply transmit, connection edges, and the docs/17 commit-then-restart order. Its FreeRTOS pump is the device-only half |
| [`provisioning`](components/provisioning) | The bundle's validation, the two-slot configuration store, the flash staging slot with its persistent transaction, and what a device reports about itself at boot |
| [`provisioning_flash`](components/provisioning_flash) | **Device only.** The provisioning stores' storage interfaces over `esp_partition` |
| [`gauge_render`](components/gauge_render) | The Gauge's renderer (D-100, GV7): a `RenderPlan` drawn with LVGL 9.6.0 by the generated style tables, TrueType value fonts (or compiled bitmaps, a build option; D-102) and bitmap labels, repainting only what a plan changed. Its host build fetches the pinned LVGL and builds both value-font options; `gauge_render_golden` and `gauge_render_golden_<style>` compare it with the golden images |
| [`product_stack`](components/product_stack) | **Device only**, but for `topic_plan.cpp` and `telemetry_layout.cpp`. Assembles the provisioning and product-protocol components from the partitions and the chip's identity, so the three products share one wiring, and hands the radio the active configuration. The two host-built files read the Hub's RT plan and its Console view's layout out of the provisioned dictionary |
| [`vectors`](components/vectors) | Host-test support that reads the committed JSON corpus, so no test carries its own copy of the expected bytes |
| [`can`](components/can) | The classic CAN frame, the docs/15 mode ladder and transmit policy, and `Bus` over a hardware-neutral `Controller` |
| [`slcan`](components/slcan) | LAWICEL SLCAN over `can::Bus` (D-038) |
| [`can_twai`](components/can_twai) | **Device only.** `can::Controller` on the ESP32-S3 TWAI peripheral. Holds no policy, so it has no host test and is not in the host build |

`link_usb` is the other implementation named in
[`../docs/12-system-overview.md`](../docs/12-system-overview.md) § 3. It is not written yet.

The protocol bench's own logic, `bench_core`, is host-built from this tree's
[`CMakeLists.txt`](CMakeLists.txt) so its tests run with everything else, but it lives in
[`../tools/protocol_bench/components`](../tools/protocol_bench/components), not here: it
carries the committed vectors' public test keys, and no product build searches that directory
(D-060).

## What does not belong in a component

- Anything that only compiles under ESP-IDF, in a component that claims to be host-testable.
  If it needs `esp_wifi` or `driver/twai.h`, that part belongs in a link or driver component
  behind an interface the rest of the tree is written against.
- Wire formats and byte layouts invented here. `../docs/14-wire-format.md` is normative for
  frozen fields and `../docs/17-mvp-usb-protocol.md` for the USB product protocol; a
  component implements them and proves it against `../schema/testvectors/`.
- Vehicle constants. The 2014 STI is a `VehicleProfile` input artifact, not conditions
  compiled into shared firmware.
