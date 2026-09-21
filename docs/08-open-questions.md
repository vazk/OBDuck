# Open questions and extension gates

This file separates questions that block the current rollout from triggers that reopen an
optional end-system extension. A deferred feature is not silently rejected, and a future
possibility does not burden MVP/V1 before its trigger exists.

## Settled for the current rollout

### First vehicle and CAN generation

The MVP/V1 target is the **2014 Subaru WRX STI** on classic CAN. MVP uses internal TWAI plus
SN65HVD230 under supervision; V1 uses an automotive-qualified classic-CAN transceiver and
power design. CAN FD is not required by this vehicle.

Still to record during vehicle-profile discovery: exact ECU part number, diagnostic bus rate,
passively available frames/signals, Subaru-specific requests, and where ISO-TP is required.

### Display count and topology

Plan for **2–8 displays**, each receiving `rt` directly over ESP-NOW. MVP/V1 has no display
data cable, head node, or position wire. A wired multi-drop fallback is an extension gate,
not current scope.

### Standalone operation and laptop path

A and the displays operate without a laptop or B after provisioning. MVP connects Electron
directly to A over USB. V1 adds B as a USB/radio courier and adds displayed-code PAKE
provisioning for C; A keeps USB-C. A future standalone B is a separate capability stage.

To make that standalone claim concrete, a provisioned A starts RT automatically on every
normal boot after validating its active profile, dictionary, and stored telemetry plan.
`SetStreaming` is a current-boot Console override and is not persisted. RT startup does not
change the separately controlled CAN transmit mode, and logging remains off until the
Console explicitly starts it.

### Logging behavior

Logging starts and stops only through an explicit Console command in MVP/V1. A Gauge cannot
start, stop, or mark a log. A later Controller derived from B needs its own explicit
credential and permission. Logging does not start from ignition, engine activity, or
telemetry startup. The normal product log contains selected decoded signals. Raw CAN remains
a development capture path in MVP; a bounded raw ring/dump can be added later if a measured
debugging workflow requires it.

### Touch

Touch is in scope for C. View switching and simple display-local actions stay local; only
display-scoped observations or peer-view events use authenticated `ctl`. They never mutate
Hub runtime/logging state. See [`10-display-ui.md`](10-display-ui.md).

## Questions that still block MVP/V1 details

1. Which initial STI signals are passive, and which require OBD/SSM/UDS polling?
2. Closed by D-066: RT uses the fixed layout. What remains open on evidence is whether the
   selected stack meets the timing, memory and RF gates of the standalone two-board plan in
   [`../rollout/PROTOCOL-BENCH.md`](../rollout/PROTOCOL-BENCH.md).
3. Which runtime and commissioning ESP-NOW channels pass installed-car RF tests?
4. Is MVP logging stored on an SD breakout or internal flash, and which storage is selected
   for the V1 production board?
5. How are prototype displays powered and fused? V1's intended result is a qualified
   two-wire 12 V/ground harness with local conversion.
6. What is the production Secure Boot v2/flash-encryption manufacturing and recovery flow?
   Development units must remain distinct because the eFuse operations are one-way.

## Conditional extension gates

These are deliberately not current-rollout blockers.

### CAN-FD A variant

Trigger: a named vehicle/bus requires CAN FD or a second simultaneous CAN channel. Then
select the controller/transceiver, redo the GPIO/SPI/storage budget, and choose an FD-capable
USB tooling protocol. Do not retrofit this complexity into the STI V1 board as insurance.

### Legacy non-CAN A variant

Trigger: a named older vehicle uses K-line, J1850, or an OEM diagnostic interface instead of
CAN. Select and qualify the electrical interface and acquisition driver for that vehicle.
The `VehicleProfile` may select a supported transport, but profile data cannot replace the
required transceiver or protocol engine. SLCAN is not the PC-tool interface for this variant.

### ECU read/write

Trigger: name the ECU part number, software family, diagnostic transport, seed/key source,
checksum algorithm, and recovery method. Stock OEM, aftermarket, and piggyback targets are
different projects. A bench ECU remains mandatory; read/archive ships before write.

### On-demand Wi-Fi/IP bulk transport

Trigger: measured ECU-image, firmware, asset, or log transfer through B/USB is unacceptable.
If added, it is a temporary bulk link behind the transport abstraction—never the always-on
telemetry path.

### Wired display fallback

Trigger: the installed 2–8-display ESP-NOW system misses stale-data/RF acceptance targets
after antenna placement and channel selection are corrected. The candidate fallback is
multi-drop CAN, not a fragile point-to-point UART chain.

### Public/multi-owner trust profile

Trigger: third-party devices join without pre-shared project secrets, one device moves
between owners/projects, provisioning becomes remote, or fleet scale makes V1 pair roots
inappropriate. Then specify certificates, revocation, address leases, ownership transfer,
and a Noise-based join. V1 PAKE remains valid for the private fleet.

### TPMS service tool/device D

Trigger: an explicit vehicle/user outcome brings the TPMS tool back into a rollout. Its
intended first scope is reading sensor IDs and passing typed observations to the Console/A.
A reliable per-wheel workflow may need 125 kHz LF hardware to trigger a nearby sensor. The
Console confirms the wheel mapping and A performs ECU registration; D never writes the
vehicle. This tool is neither a phase-2 prerequisite nor permanently rejected.

### Sender-authenticated RT

Trigger: enrolled-device telemetry forgery becomes unacceptable for the use case. Evaluate
TESLA or another loss-tolerant sender-authentication design while preserving the invariant
that `rt` never triggers consequential actions.
