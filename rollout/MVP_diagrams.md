# MVP diagrams

These diagrams are a visual companion to [`MVP.md`](MVP.md) and
[`MVP-PLAN.md`](MVP-PLAN.md). They show only the MVP, and do not yet draw its receive-only Bridge (D-069). Bridge relay, wireless provisioning,
wireless asset delivery, OTA, CAN FD, and ECU programming belong to later rollout stages.

## 1. Delivery steps and blocking gates

A **step** delivers or demonstrates a product capability. A **gate** is not another feature;
it proves that a contract used by a later step is specified and executable by its actual
endpoints. Here, **C/C++ means the firmware implementation, not device C**. G1 validates the
Hub/Gauge firmware radio contract; G2 validates the product USB contract between firmware
C/C++ and Electron Console TypeScript.

```mermaid
flowchart LR
    w0["W0 Foundations"] --> step1["Step 1 Passive CAN over USB"]
    w0 --> step3["Step 3 Gauge with simulated data"]
    step1 --> step2["Step 2 Vehicle profile and schema tools"]
    step2 --> gate1{"G1 radio wire rules pass"}
    step2 --> gate2{"G2 USB product protocol passes"}
    gate1 --> step4["Step 4 two-board protocol bench"]
    step3 --> step4
    step4 --> step5["Step 5 live telemetry to Gauges"]
    gate2 --> step6["Step 6 MVP Console<br/>project, provisioning, live view"]
    step5 --> step6
    step6 --> step7["Step 7 Console commands and Gauge status"]
    step7 --> step8["Step 8 commanded logging"]
    step8 --> step9["Step 9 installed-car acceptance"]

    style w0 fill:#C2E5FF,stroke:#3DADFF
    style gate1 fill:#FFECBD,stroke:#FFC943
    style gate2 fill:#FFECBD,stroke:#FFC943
```

The executable part of G1 depends on the host firmware vector runner created in step 2. The
protocol bench in step 4 cannot invent its own KDF, replay, or beacon rules. G2 similarly
prevents the step-6 Console from inventing USB framing and provisioning behavior inside UI
code.

W0 and the gates are defined in [`MVP-PLAN.md`](MVP-PLAN.md); they expand the nine product
milestones in [`MVP.md`](MVP.md) without renumbering them.

| Package | What it actually produces | When it can run |
|---|---|---|
| W0 | Pinned toolchain, repository build skeleton, host `link_loopback`, unit-test and CI foundation | Start now |
| Step 1 | Safe Hub CAN hardware path, modes 0–2, separate SLCAN CDC, and a verified passive STI capture | After W0 and after the TX-disable OR gate is available |
| Step 2 | STI vehicle profile, stored-capture replay, schema generator, bounded control schema, firmware host-vector runner, and generated Console types | After step 1 provides a trusted capture |
| Step 3 | SH8601/FT3168/LVGL Gauge rendering simulated values with stale-data behavior | After W0, in parallel with steps 1–2 |
| G1 | Firmware C/C++ matches the nonce, AEAD, replay, KDF, and beacon vectors; host tests pass before the two-board measurement | Specification work may run earlier; it closes only after step 2 provides the firmware runner |
| G2 | Firmware C/C++ and Console TypeScript agree on direct-USB framing, discovery/status, provisioning, and live-telemetry messages; parser fuzzing and local-only dispatcher tests pass | Starts after step 2; closes after the step-5 telemetry source exists and before step 6 |

Thus “ready to begin” does not mean steps 1–3 all start simultaneously. Start W0; then run
step 3 beside the step-1-to-step-2 vehicle track. After step 2, G1 and G2 can proceed in
parallel. Step 4 starts only when both step 3 and G1 are complete. Step 6 needs both step 5
and G2.

## 2. MVP component topology

The Hub is the only vehicle-bus endpoint and the only legitimate telemetry publisher. The
Console connects directly to the Hub or one Gauge at a time for MVP provisioning. Every Gauge
receives runtime telemetry directly from the Hub; there is no display data chain.

```mermaid
flowchart LR
    subgraph vehicle ["2014 Subaru WRX STI"]
        canBus["Classic CAN bus"]
    end

    subgraph hubUnit ["Hub"]
        canFront["TWAI and SN65HVD230"]
        acquisition["Acquisition and decode"]
        radioHub["ESP-NOW publisher and CTL server"]
        logStore[("Commanded run logs")]
        usbHub["Composite USB device"]
    end

    subgraph gaugeFleet ["Gauge fleet"]
        gaugeOne["Gauge 1"]
        gaugeTwo["Gauge 2"]
        gaugeMore["Gauge 3 to 8"]
    end

    subgraph laptop ["Laptop"]
        consoleApp["MVP Console<br/>project, provisioning, live view"]
        canTools["can-utils, python-can, SavvyCAN"]
        secretStore[("Protected secret store")]
    end

    canBus -->|"CAN frames"| canFront
    canFront -->|"Frames and responses"| acquisition
    acquisition -->|"Decoded samples"| radioHub
    acquisition -->|"Selected samples"| logStore
    radioHub ==>|"Encrypted broadcast RT"| gaugeOne
    radioHub ==>|"Encrypted broadcast RT"| gaugeTwo
    radioHub ==>|"Encrypted broadcast RT"| gaugeMore
    radioHub <-->|"Pairwise status and peer proof"| gaugeOne
    radioHub <-->|"Pairwise status and peer proof"| gaugeTwo
    radioHub <-->|"Pairwise status and peer proof"| gaugeMore
    consoleApp <-->|"Product CDC"| usbHub
    consoleApp <-->|"Provisioning USB when attached"| gaugeOne
    canTools <-->|"SLCAN CDC"| usbHub
    consoleApp -->|"Reads secret references"| secretStore
    usbHub <--> acquisition

    style vehicle fill:#D9D9D9,stroke:#B3B3B3
    style hubUnit fill:#C2E5FF,stroke:#3DADFF
    style gaugeFleet fill:#CDF4D3,stroke:#66D575
    style laptop fill:#DCCCFF,stroke:#874FFF
```

## 3. The Hub's direct USB and CAN-tool paths

One physical USB-C connection exposes two separate logical serial interfaces. They are not
multiplexed inside one byte stream.

```mermaid
flowchart LR
    usbCable["Hub USB-C cable"] --> usbDevice["TinyUSB composite device"]
    usbDevice --> productCdc["Console product CDC"]
    usbDevice --> slcanCdc["Raw-CAN SLCAN CDC"]

    productCdc -->|"COBS, CRC-16, protobuf"| productApi["Provisioning, status, commands, telemetry, logs"]
    slcanCdc -->|"LAWICEL SLCAN"| canAdapter["Classic-CAN adapter behavior"]

    consoleApp["Console"] <-->|"Product records"| productCdc
    genericTools["Existing CAN tools"] <-->|"SLCAN text frames"| slcanCdc

    canAdapter --> canPolicy["CAN mode and TX gate"]
    productApi --> canPolicy
    canPolicy --> vehicleCan["Vehicle CAN"]

    style productCdc fill:#C2E5FF,stroke:#3DADFF
    style slcanCdc fill:#CDF4D3,stroke:#66D575
    style canPolicy fill:#FFECBD,stroke:#FFC943
```

The product interface is for OBDuck operations. SLCAN makes the Hub look like a conventional
classic-CAN adapter to existing tools. SLCAN is never wrapped in COBS, and product messages
never appear on the SLCAN port. Both paths still obey the Hub's CAN mode and physical
`TX_ENABLE` gate. Raw transmission is therefore not enabled merely because a PC opened the
SLCAN port.

USB provisioning is authorized by direct physical possession in MVP. Its stream is not
encrypted; project secrets are stored by the Console in the operating system's protected
credential store. MVP hardware remains an explicitly unsecured development prototype until
the V1 secure-boot and flash-encryption flow exists.

## 4. MVP USB provisioning sequence

The Console reserves the Hub's stable ID before any physical Hub is connected. This lets it
derive every Hub-to-Gauge relationship while provisioning Gauges first. The Hub is connected
last and receives the complete roster.

```mermaid
sequenceDiagram
    title MVP direct-USB provisioning
    participant Operator
    participant Console
    participant Gauge
    participant Hub

    Operator->>Console: Create STI project
    Console->>Console: Generate project key and reserve Hub ID
    Operator->>Gauge: Connect Gauge by USB
    Console->>Gauge: Hello and read factory MAC
    Console->>Console: Assign Gauge ID and unique pair root
    Console->>Gauge: BeginProvision manifest and transaction
    Console->>Gauge: Write bounded chunks
    Console->>Gauge: CommitProvision
    Gauge-->>Console: Activated project revision
    Operator->>Console: Repeat for each Gauge
    Operator->>Hub: Connect Hub by USB last
    Console->>Hub: Hello and bind reserved Hub ID
    Console->>Hub: Provision project and complete roster
    Hub-->>Console: Activated project revision
```

Provisioning writes inactive staging and activates it atomically only after target, size,
schema, and SHA-256 checks pass. Cable removal or power loss before commit leaves the previous
configuration active.

## 5. Runtime discovery and peer binding

The project-group key can prove project membership but cannot prove that another enrolled
device is specifically the Hub. A Gauge therefore treats a valid project beacon as discovery
only and commits the observed radio MAC after a pairwise-authenticated exchange.

```mermaid
sequenceDiagram
    title Gauge discovers and verifies the Hub
    participant Hub
    participant Radio
    participant Gauge

    Hub-)Radio: ProjectBeacon under broadcast key
    Radio-)Gauge: Beacon plus observed source MAC
    Gauge->>Gauge: Check project, Hub ID, revision, dictionary
    Gauge->>Gauge: Install candidate MAC with derived LMK
    Gauge->>Hub: Pairwise GetStatus with zero boot nonce
    Hub-->>Gauge: Authenticated status and current boot nonce
    Gauge->>Gauge: Commit verified Hub peer
```

A pending candidate never evicts a previously verified Hub. A higher project revision or
unexpected dictionary hash puts the Gauge into an out-of-sync state rather than allowing it
to render data under the wrong contract.

## 6. Runtime telemetry, beacons, and commands

“Multicast” in informal project discussion means an ESP-NOW broadcast received by many
Gauges. It is not IP multicast. MVP sends no actionable command by broadcast.

```mermaid
sequenceDiagram
    title MVP runtime traffic
    participant VehicleCAN
    participant Hub
    participant GaugeOne
    participant GaugeTwo
    participant Console

    Hub->>Hub: Validate stored project and auto-start RT
    VehicleCAN-)Hub: CAN frames and diagnostic replies
    Hub->>Hub: Decode and timestamp acquisition groups
    Hub-)GaugeOne: Broadcast RT under project key
    Hub-)GaugeTwo: Same broadcast RT packet
    Hub-)GaugeOne: Project and Status beacons at 1 Hz
    Hub-)GaugeTwo: Same beacon packets
    GaugeOne->>Hub: Pairwise GetStatus for reconciliation
    Hub-->>GaugeOne: Authenticated non-mutating status
    Console->>Hub: Direct USB SetStreaming with boot nonce
    Hub-->>Console: CommandResult with state revision
    Console->>Hub: Direct USB StartLog with boot nonce
    Hub-->>Console: Product-protocol response
    Hub->>Hub: Store selected decoded samples
```

The initial RT start is Hub boot policy, so the normal Gauge path needs no attached Console or
Bridge. A Console `SetStreaming` change lasts only for that Hub boot; restarting restores
automatic RT startup. Logging and CAN transmit mode remain separate and do not auto-enable.

The traffic classes are deliberately different:

| Traffic | Delivery | Authentication | May cause an action? |
|---|---|---|---|
| RT telemetry | ESP-NOW broadcast; lossy; latest value wins | Application AEAD with project broadcast key | No |
| Project and status beacons | ESP-NOW broadcast at 1 Hz; no retry | Application AEAD with project broadcast key | No; discovery and UI status only |
| Gauge-to-Hub status/peer proof | ESP-NOW unicast with bounded retry | Pairwise application AEAD plus native ESP-NOW LMK | No; Hub mutations from a Gauge are always denied |
| Console-to-Hub commands | Direct product USB request/response | Physical USB possession in MVP; idempotent command semantics | Yes, subject to command and CAN safety policy |

Broadcast packets are application-encrypted because native ESP-NOW does not encrypt
broadcast/multicast frames. Group authentication prevents outsiders from reading or forging
them, but another enrolled device holding the group key could forge one. Therefore RT and
beacons are strictly advisory. MVP has no state-changing radio command path: the Console uses
direct USB, and a Gauge's authenticated radio identity still has no Hub mutation permission.

## 7. Console command freshness and retry behavior

```mermaid
sequenceDiagram
    title Console command with target boot identity
    participant Console
    participant Hub

    Console->>Hub: USB GetStatus
    Hub-->>Console: Current boot nonce and state revision
    Console->>Hub: USB SetStreaming with request ID and boot nonce
    Hub->>Hub: Validate Console authority, revision, and nonce
    Hub->>Hub: Apply desired state once and cache result
    Hub-->>Console: CommandResult
    Console->>Hub: Retry after lost response or reconnect
    Hub->>Hub: Read cached result without mutation
    Hub-->>Console: Same CommandResult
```

The transport `epoch` belongs to the sender and prevents AEAD nonce reuse. The random
`boot_nonce` belongs to the command target and prevents a command captured before a Hub
reboot from being applied afterward. The `request_id` makes a Console retry safe if a USB
response is lost or the cable reconnects during the same Hub boot. None of this grants
authority to a Gauge: its pairwise channel remains limited to non-mutating status, peer proof,
and link maintenance.
