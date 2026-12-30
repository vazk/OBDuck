# Library and prior-art survey

Rule of thumb applied throughout: **reuse anything that is a solved standard (CAN, ISO-TP,
protobuf, LVGL, USB); write only what is specific to this system's shape
(telemetry-plan/session logic, project lifecycle, and an optimized RT codec only if the
nanopb spike proves one necessary).**

Status is scoped: ✅ means use in the applicable accepted profile, 🧪 means evaluate in the
named rollout spike, and ⏭️ means a conditional end-system extension—not a dependency to add
to MVP/V1 pre-emptively.

## Framework

- **ESP-IDF 5.x** (not Arduino). You need TinyUSB control, TWAI driver internals, flash
  encryption/secure boot, PSRAM tuning and the component registry. Arduino-as-a-component
  is available if you want a specific Arduino library, but the base should be IDF.

## CAN / OBD-II / UDS

| Thing | What it gives you | Use it? |
|---|---|---|
| `driver/twai.h` (IDF) | Native CAN 2.0 driver, alerts, listen-only mode | ✅ yes |
| IDF 5.5+ `esp_driver_twai` node API | Newer, cleaner TWAI API | ✅ prefer if on 5.5+ |
| `acan2517FD` / `MCP_CAN_FD` | MCP2518FD driver (CAN-FD over SPI) | ⏭️ conditional CAN-FD A variant only |
| `isotp-c` (lishen2) | ISO 15765-2 segmentation, small and portable | ✅ port it |
| `bri3d/esp32-isotp-ble-bridge` | Working ESP32 ISO-TP implementation used for real VW flashing | ✅ read it — closest prior art to your phase 2 |
| `bri3d/VW_Flash` | Full UDS flashing toolchain: security access, compression, checksums, RSA bypass | 📖 reference for what phase 2 actually involves |
| `collin80/ESP32RET` | ESP32 CAN-tool reference with LAWICEL/SLCAN mode | 📖 reference only; implement the selected SLCAN surface, not GVRET |
| `meatpi/WiCAN` | Open-source ESP32 OBD dongle: ELM327 emulation, SocketCAN over TCP | 📖 reference for the dongle product shape |
| `MagnusThome/RejsaCAN-ESP32` | ESP32(-S3) OBD-powered CAN board with auto-shutdown | 📖 **hardware** reference, esp. the power path |
| `iDoka/awesome-canbus` | Curated index of everything above | 📖 start here when stuck |

**Strong recommendation for device A** (device B has no CAN hardware): implement **SLCAN
(LAWICEL ASCII)** early, even
before your own protocol is good. It's a trivial text protocol, and it immediately gives
you Linux `slcand` + `can-utils` (`candump`, `cansniffer`, `cangen`), python-can, and
SavvyCAN. You will spend a lot of phase 1 figuring out *what your car actually puts on the
bus*, and these tools are far better at that than anything you'll write.

Keep this raw-CAN CDC interface separate from the Console's COBS-framed product protocol.
GVRET is not implemented unless SLCAN later fails a measured host-platform or throughput
requirement.

## Serialization

| Thing | Verdict |
|---|---|
| **nanopb** | ✅ The `ctl` plane and the USB product protocol, vendored at the tag `versions.json` pins (D-059, D-065). Static allocation, no malloc, and the same `.proto` the Console consumes through `ts-proto`. **Not the `rt` plane**: D-066 selected the fixed layout for that. |
| TinyCBOR | Fine alternative if you dislike codegen; self-describing costs bytes. Not needed if you have nanopb. |
| MessagePack (`cmp`) | Same tradeoff as CBOR. No reason to prefer it here. |
| FlatBuffers / Cap'n Proto | Zero-copy is attractive but the C tooling is heavy for this scale. Skip. |
| **Fixed-layout `rt` body** | ✅ Selected for the `rt` plane by D-066, and frozen in [`14-wire-format.md`](14-wire-format.md). It was never a fallback in the end: the layout was chosen on its own merits and the bench now measures the selected stack rather than choosing between two. |

**How nanopb is integrated: the runtime is vendored into `lib_firmware` at the pinned tag,
and the generator is installed with pip at that same version** (both pins in
`versions.json`). It is **not** an Espressif component-registry package — it is published
under neither `nanopb/nanopb` nor `espressif/nanopb`, and the pinned tag ships no
`idf_component.yml` — so nothing here may assume a registry fetch.

What makes it cheap to adopt is the runtime's shape, not a package manager: **three `.c`
files and their headers, written to be dropped into a project.** Vendoring keeps the host and
device builds compiling byte-identical code, needs no network at build time, and preserves
the offline clean-checkout build W0 requires. Generated `.pb.c`/`.pb.h` are committed and CI
re-runs generation as a check step, exactly like the other `gen_schema.py` outputs. An
`idf_component.yml` git reference was rejected because it feeds only the ESP-IDF build,
leaving host tests needing a second mechanism for the same library.

**nanopb is firmware-only.** The Console reads the same `.proto` through `ts-proto` and never
links the C runtime.

## Wireless

| Thing | Verdict |
|---|---|
| ESP-NOW (IDF built-in) | ✅ The link layer. Know its limits (R-05). |
| **`espressif/esp-now` component** | ❌ **Evaluated, not adopted (D-073).** Its security, provisioning, retransmission, forwarding and OTA duplicate designs already frozen or scheduled here, and its header costs frame bytes. Its remote debug module stays a candidate for reading a Gauge's log in the car. |
| ESP-IDF `protocomm_security2` | ❌ **Evaluated, session not adopted (D-096).** Its AES-GCM session keeps one implicit counter for both directions, and one lost response ends it. Its SRP6a math, `esp_srp.c` and `esp_srp_mpi.c`, is adopted: vendored unmodified at `lib_firmware/third_party/esp_srp` and compiled on the host and the device, without protocomm or protobuf-c. V1's records are ChaCha20-Poly1305 inside OBDuck's bootstrap frame. |
| ESP-MESH-Lite | ❌ Solves routing/tree topology you don't have. |
| ESP-WIFI-MESH | ❌ Far too heavy. |
| BLE | 🤔 Worth considering as a *second* path for a phone app later. Not needed for phase 1. |

## Crypto

The transport needs four primitives and nothing else: **SHA-256, HMAC-SHA256, HKDF-SHA256 and
ChaCha20-Poly1305**, the set [`14-wire-format.md`](14-wire-format.md) names. They sit behind
the thin backend interface in `lib_firmware`'s `crypto` component, so picking a provider is a
backend selection, not a rewrite.

| Thing | Verdict |
|---|---|
| **mbedTLS** | ✅ The selected backend for all four primitives, on **both** the device build and the host build. Ships with ESP-IDF, so firmware gains no new dependency and no registry assumption to be wrong about; it is also the path to the S3's DS/HMAC peripheral integration. |
| **`@noble/ciphers`** (Console) | ✅ The Console's ChaCha20-Poly1305 for the V1 envelopes and the bootstrap's sealed records (D-111), behind `app_console/src/protocol/aead.ts`. Electron's BoringSSL has no ChaCha20-Poly1305, so Node's `crypto` cannot provide it in the app. Pure JavaScript, no dependencies, audited by Cure53 in 2024. It makes no constant-time promise; the targets seal and open with mbedTLS. The Console's SHA-256, HMAC and HKDF stay on `node:crypto`, which BoringSSL provides. |
| libsodium | ❌ Considered and rejected. Its misuse-resistant API is a genuine advantage — hard to reuse a nonce, hard to skip a tag check — and it also carries X25519 and Ed25519 if a later trust profile needs them. It loses on assurance: it is a second dependency on the *device* as well as the host, acquired from the component registry, which is the route that proved wrong for nanopb, and the surface it guards here is one AEAD call and one HKDF call behind an interface this repo owns. |
| **Noise Protocol Framework** (`noise-c`, MIT) | ⏭️ Deferred for MVP/V1. The private fleet uses provisioned pair roots and explicit key derivation. Reconsider Noise with certificates when multi-owner or third-party enrollment is real. |
| ESP32-S3 **HMAC peripheral + eFuse key block** | ✅ A key software can never read. The best available answer for device identity on this silicon, and unaffected by the backend choice above. |

**One backend on both sides, because assurance is what is actually at stake.** A split
backend means the code tested on the laptop is not the code that ships in the car.
Known-answer vectors catch functional divergence, but not timing behaviour, stack usage, or a
compiler-specific defect on the side nobody exercised.

**The hardware-acceleration argument is close to irrelevant here.** The S3 accelerates
SHA-256, but the operation running continuously is **ChaCha20-Poly1305 at up to 60 Hz, and
the S3 has no ChaCha engine** — that hot path is software under any backend. The SHA
accelerator serves HMAC and HKDF, which run at provisioning and join, not per frame. AES-GCM
would reach the AES accelerator, but ChaCha20 is chosen on timing-footgun grounds
([`05-security.md`](05-security.md)), and that choice is upstream of this one.

**The cost, stated plainly: the host build takes on a third-party dependency.** W0's property
that host tests build offline from a clean checkout is not optional, so it must be preserved
by vendoring mbedTLS or by a documented install step. The host-side version pin is in
`versions.json`; the device-side copy comes from the pinned ESP-IDF and is not a second
dependency to track.

## Display

| Thing | Verdict |
|---|---|
| **LVGL 9.x** | ✅ The UI toolkit. Mature, good ESP-IDF integration, JPEG/PNG decoders, and real partial-refresh support. |
| `esp_lcd` + `esp_lcd_panel_io_spi` (QSPI mode) | ✅ The panel transport. IDF-native, DMA. |
| **`espressif/esp_lcd_sh8601`** | ✅ The panel driver for the chosen board (D-006), driving both controllers the board ships with, as the vendor's demo does. Upstream of `waveshare/esp_lcd_sh8601`, which differs by a default init sequence this project does not use and by lacking the upstream 2.0.1 fix that propagates `tx_color` errors out of `draw_bitmap`. Pinned in `versions.json`. `maucke/esp_lcd_sh8601` is another fork. |
| **`espressif/esp_lcd_touch_ft5x06`** | ✅ Touch driver for the FT3168. Waveshare's own 1.8″ BSP drives FT3168 and FT6146 through it, and its demo for this board reads the same registers. The FT3168 datasheet publishes no register map, so this rests on that precedent until tested. Pinned in `versions.json`. |
| `espressif/esp_lcd_co5300` | 🤔 Exists and is maintained. Not needed: the vendor drives the CO5300 on this board through `esp_lcd_sh8601`. |
| `Xinyuan-LilyGO/T-Display-S3-AMOLED-1.43-1.75` | 📖 Board support + examples if you go LilyGO/SH8601. |
| Waveshare ESP32-S3-Touch-AMOLED-1.43 wiki/demos | 📖 Schematic, demo code and board-support reference. The product lists SH8601/CO5300 panels and FT3168/FT6146 touch; see [`10-display-ui.md`](10-display-ui.md). |
| `moononournation/Arduino_GFX` | 🤔 Broad AMOLED controller support, but Arduino-flavoured. Useful for quick bringup, not for the final IDF build. |
| **`esp-bsp`** (Espressif board support packages) | ✅ Check whether your exact board is in here first — it saves the entire panel bringup. |
| **Squareline Studio / EEZ Studio** | 🤔 GUI designers that emit LVGL code. Tempting for gauge layouts; be careful, generated UI code is hard to keep in sync with a data-driven layout system. |

## Host side (Electron)

| Thing | Verdict |
|---|---|
| `node-serialport` | ✅ CDC-ACM from Electron, cross-platform. Watch out for native-module rebuild pain — use prebuilds. |
| `ts-proto` | ✅ Selected. Generates from the same `.proto` the firmware uses, run by `tools/gen_ts_proto.py` with the output committed. Its runtime is `@bufbuild/protobuf`, **not** `protobufjs`, which carried an unfixed critical advisory when the Console adopted a generated codec. |
| `esbuild` (MIT) | ✅ Build-time-only renderer bundler. It lets the sandboxed browser entry import the framework-independent display model without adding a runtime UI framework. |
| WebUSB / `usb` (libusb) | 🤔 Only if you move to a vendor interface for throughput. |
| `uPlot` / `ECharts` | ✅ For live telemetry plots — `uPlot` in particular handles 60 Hz streaming charts without melting. |
| SavvyCAN | 📖 Don't rebuild it. Support its protocol and use it. |

## Optional future TPMS service tool

- **`rtl_433`** — has decoders for many TPMS sensor families (Schrader, Citroen, Ford,
  Toyota, Renault…). Port the relevant ones; the modulation and framing details are the
  hard-won part. Use it to identify sensors; ECU registration remains a Console-confirmed
  command executed by A. Do not add it unless the TPMS tool returns to a rollout.
- **CC1101** driver + raw/async mode for 315/433 MHz RX (and TX for programming).
- LF 125 kHz activation coil for sensor programming — no library will help; this is
  hardware plus per-brand reverse engineering.

## What you should write yourself

1. The **signal-dictionary generator** (`tools/gen_schema.py`) and, only if the nanopb spike
   fails, the optimized RT codec.
2. The **telemetry-plan and session layer** (stored plan, automatic RT startup, bounded
   Console-authorized runtime commands, rate arbitration, schema negotiation).
3. The **`ctl` ARQ transport**, over ESP-IDF's `esp_now` API (D-073).
4. A **wired display-link protocol** only if RF testing activates that fallback.
5. The **provisioning ceremony** and key lifecycle.
6. The **gauge rendering layer** on top of LVGL (a data-driven layout interpreter, so
   layouts are data pushed from the laptop, not code compiled into the display).
