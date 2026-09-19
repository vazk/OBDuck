# Library and prior-art survey

Rule of thumb applied throughout: **reuse anything that is a solved standard (CAN, ISO-TP,
protobuf, LVGL, USB), write anything that is specific to this system's shape (the RT frame
codec, the pub/sub session layer, the chain protocol).**

## Framework

- **ESP-IDF 5.x** (not Arduino). You need TinyUSB control, TWAI driver internals, flash
  encryption/secure boot, PSRAM tuning and the component registry. Arduino-as-a-component
  is available if you want a specific Arduino library, but the base should be IDF.

## CAN / OBD-II / UDS

| Thing | What it gives you | Use it? |
|---|---|---|
| `driver/twai.h` (IDF) | Native CAN 2.0 driver, alerts, listen-only mode | ✅ yes |
| IDF 5.5+ `esp_driver_twai` node API | Newer, cleaner TWAI API | ✅ prefer if on 5.5+ |
| `acan2517FD` / `MCP_CAN_FD` | MCP2518FD driver (CAN-FD over SPI) | ✅ if you take the FD path (R-01) |
| `isotp-c` (lishen2) | ISO 15765-2 segmentation, small and portable | ✅ port it |
| `bri3d/esp32-isotp-ble-bridge` | Working ESP32 ISO-TP implementation used for real VW flashing | ✅ read it — closest prior art to your phase 2 |
| `bri3d/VW_Flash` | Full UDS flashing toolchain: security access, compression, checksums, RSA bypass | 📖 reference for what phase 2 actually involves |
| `collin80/ESP32RET` | GVRET protocol on ESP32, SavvyCAN-compatible, has LAWICEL/SLCAN mode | ✅ crib the GVRET framing for **device A** |
| `meatpi/WiCAN` | Open-source ESP32 OBD dongle: ELM327 emulation, SocketCAN over TCP | 📖 reference for the dongle product shape |
| `MagnusThome/RejsaCAN-ESP32` | ESP32(-S3) OBD-powered CAN board with auto-shutdown | 📖 **hardware** reference, esp. the power path |
| `iDoka/awesome-canbus` | Curated index of everything above | 📖 start here when stuck |

**Strong recommendation for device A** (device B has no CAN hardware): implement **SLCAN
(LAWICEL ASCII)** early, even
before your own protocol is good. It's a trivial text protocol, and it immediately gives
you Linux `slcand` + `can-utils` (`candump`, `cansniffer`, `cangen`), python-can, and
SavvyCAN. You will spend a lot of phase 1 figuring out *what your car actually puts on the
bus*, and these tools are far better at that than anything you'll write.

## Serialization

| Thing | Verdict |
|---|---|
| **nanopb** | ✅ Control plane. Static allocation, no malloc, ESP component registry package, `.proto` shared with the Electron app via `ts-proto`. |
| TinyCBOR | Fine alternative if you dislike codegen; self-describing costs bytes. Not needed if you have nanopb. |
| MessagePack (`cmp`) | Same tradeoff as CBOR. No reason to prefer it here. |
| FlatBuffers / Cap'n Proto | Zero-copy is attractive but the C tooling is heavy for this scale. Skip. |
| **Hand-written packed RT frame** | ✅ Real-time plane. ~150 lines, generated from `signals.yaml`. See [`12-system-overview.md`](12-system-overview.md) §6 for why, [`14-wire-format.md`](14-wire-format.md) for the bytes. |

## Wireless

| Thing | Verdict |
|---|---|
| ESP-NOW (IDF built-in) | ✅ The link layer. Know its limits (R-05). |
| **`espressif/esp-now` component** | ✅ **Read this before writing anything.** ECDH + AES128-CCM security, group provisioning, multi-device OTA over ESP-NOW, debug transport. Either adopt it or lift its ideas; don't reinvent blind. |
| ESP-MESH-Lite | ❌ Solves routing/tree topology you don't have. |
| ESP-WIFI-MESH | ❌ Far too heavy. |
| BLE | 🤔 Worth considering as a *second* path for a phone app later. Not needed for phase 1. |

## Crypto

| Thing | Verdict |
|---|---|
| **Noise Protocol Framework** (`noise-c`, MIT) | ✅ **Adopt for the join handshake and all pairwise `ctl` sessions (D-018).** Gives proof of possession, transcript binding, forward secrecy and correct nonce handling by construction. WireGuard uses `Noise_IK`. Hand-rolling this layer is where projects of this kind get broken. |


- **libsodium** — available as an IDF component; gives you X25519, Ed25519,
  ChaCha20-Poly1305 with a hard-to-misuse API. Preferred.
- **mbedTLS** — ships with IDF, backed by the S3's hardware AES/SHA/HMAC/DS peripherals.
  Use for AES-GCM if you want the accelerator, and for the DS/HMAC peripheral integration.
- ESP32-S3 **HMAC peripheral + eFuse key block** — key that software can never read. The
  best available answer for device identity on this silicon.

## Display

| Thing | Verdict |
|---|---|
| **LVGL 9.x** | ✅ The UI toolkit. Mature, good ESP-IDF integration, JPEG/PNG decoders, and real partial-refresh support. |
| `esp_lcd` + `esp_lcd_panel_io_spi` (QSPI mode) | ✅ The panel transport. IDF-native, DMA. |
| **`waveshare/esp_lcd_sh8601`** | ✅ The driver for the chosen board (D-006). Also `waveshareteam/Waveshare-ESP32-components` on GitHub, and `maucke/esp_lcd_sh8601` as an alternative fork. |
| `Xinyuan-LilyGO/T-Display-S3-AMOLED-1.43-1.75` | 📖 Board support + examples if you go LilyGO/SH8601. |
| Waveshare ESP32-S3-Touch-AMOLED wiki/demos | 📖 Board support if you go Waveshare/CO5300. |
| `moononournation/Arduino_GFX` | 🤔 Broad AMOLED controller support, but Arduino-flavoured. Useful for quick bringup, not for the final IDF build. |
| **`esp-bsp`** (Espressif board support packages) | ✅ Check whether your exact board is in here first — it saves the entire panel bringup. |
| **Squareline Studio / EEZ Studio** | 🤔 GUI designers that emit LVGL code. Tempting for gauge layouts; be careful, generated UI code is hard to keep in sync with a data-driven layout system. |

## Host side (Electron)

| Thing | Verdict |
|---|---|
| `node-serialport` | ✅ CDC-ACM from Electron, cross-platform. Watch out for native-module rebuild pain — use prebuilds. |
| `ts-proto` or `protobufjs` | ✅ Decode the same `.proto` the firmware uses. |
| WebUSB / `usb` (libusb) | 🤔 Only if you move to a vendor interface for throughput. |
| `uPlot` / `ECharts` | ✅ For live telemetry plots — `uPlot` in particular handles 60 Hz streaming charts without melting. |
| SavvyCAN | 📖 Don't rebuild it. Support its protocol and use it. |

## TPMS (phase 2)

- **`rtl_433`** — has decoders for many TPMS sensor families (Schrader, Citroen, Ford,
  Toyota, Renault…). Port the relevant ones; the modulation and framing details are the
  hard-won part.
- **CC1101** driver + raw/async mode for 315/433 MHz RX (and TX for programming).
- LF 125 kHz activation coil for sensor programming — no library will help; this is
  hardware plus per-brand reverse engineering.

## What you should write yourself

1. The **RT frame codec** and signal-dictionary generator (`tools/gen_schema.py`).
2. The **session/pub-sub layer** (subscriptions, rate arbitration, schema negotiation).
3. The **`ctl` ARQ transport** — unless `espressif/esp-now`'s OTA transport fits, in which
   case extend that.
4. The **chain protocol** (enumeration, forwarding discipline, hot-plug).
5. The **provisioning ceremony** and key lifecycle.
6. The **gauge rendering layer** on top of LVGL (a data-driven layout interpreter, so
   layouts are data pushed from the laptop, not code compiled into the display).
