# Addressing, roster and the manager role

## Does ESP-NOW have IP addressing?

**No.** ESP-NOW is a link-layer protocol built on 802.11 vendor-specific action frames. No
IP, no DHCP, no routing, no ports, no sockets. The only address is the **6-byte MAC**, and
"the network" is not a thing the radio knows about — it is just a shared Wi-Fi channel plus
whatever agreement your application layer imposes on top.

So there is nothing to assign `1.1.1.1` to. But the underlying instinct — short, stable,
role-encoded addresses assigned by a manager — is right, and you get it by putting a
**logical address in your own frame header**.

## Three ways to address, and why one wins

### Option 1 — encode role/index in the MAC (`esp_wifi_set_mac`). Don't.

You *can* override the MAC and encode `role:index` into it (as a locally-administered
address: set bit 0x02 of the first octet, clear the multicast bit; ESP-IDF also requires the
STA and AP MACs to differ). It's tempting because ESP-NOW already addresses by MAC.

Reasons not to:

- **Replacing a failed display becomes a reflash.** Address assignment belongs to
  provisioning, not to the hardware image.
- **You lose the factory-unique MAC** as an inventory and debugging handle. (The eFuse base
  MAC is still readable via `esp_efuse_mac_get_default()`, but now it disagrees with what's
  on the air, which is exactly the kind of thing that wastes an afternoon.)
- **MACs are trivially spoofed**, and baking identity into one invites treating it as
  identity. Identity is the keypair and the certificate; see below.
- It costs 6 bytes in every frame where 1 would do.

### Option 2 — logical address in your own header. ✅ Recommended.

One byte, `dst` and `src`, in the frame header. Assigned by the manager at provisioning,
stored in NVS, tracked in a roster.

```
0x00        broadcast / "any"
0x01        device A — the manager (exactly one)
0x10–0x1F   device B class   (host link, later the standalone controller)
0x20–0x3F   device C class   (displays, up to 32)
0x40–0x4F   device D class   (TPMS and future accessories)
0xF0–0xFE   reserved / diagnostics
0xFF        reserved
```

Range-per-role costs nothing and buys a lot: filtering is a compare-and-mask, a packet
capture is readable at a glance, and "is this a display?" is answerable without the roster.
This maps directly onto your `1.1.1.1 / 1.1.1.2 / 1.1.1.3+` idea, with the role boundaries
made explicit.

### Option 3 — addressed broadcast, and skip the peer table entirely

This one is worth understanding because **it dissolves R-05's peer ceiling.**

ESP-NOW's 20-peer / 17-encrypted limits apply to the **send** path — you must
`esp_now_add_peer()` before you can unicast to a MAC. But:

- Broadcast needs exactly **one** peer entry (`ff:ff:ff:ff:ff:ff`), regardless of how many
  devices are listening.
- **Receiving does not require the sender to be in your peer list.** The peer table governs
  sending, not receiving.

So if every frame carries a `dst` byte and receivers filter on it, you can address any
number of devices with a single peer entry and zero peer management. At 8 displays plus
device B plus future device D accessories you are otherwise uncomfortably close to a
ceiling you cannot raise.

**Recommendation: addressed broadcast is the default path for everything.** Add real
unicast peers only for `ctl` bulk transfers where the link-layer ACK is worth having — a
handful at a time, added and removed around the transfer. You get the peer table's benefits
without living inside its limits.

The tradeoff: every device's radio wakes for every frame. Irrelevant here — every device is
mains- or vehicle-powered, and filtering a byte is free.

## Frame header

```c
typedef struct __attribute__((packed)) {
    uint8_t  magic;         // 0xA7
    uint8_t  version;       // proto_version minor; major is negotiated on join
    uint8_t  dst;           // logical address, 0x00 = broadcast
    uint8_t  src;           // logical address of the sender
    uint8_t  plane;         // RT | CTL
    // ... plane-specific header follows
} NetHeader;
```

Four bytes of addressing overhead on a 144-byte telemetry frame. Cheap.

## Device A as manager — yes, with one split

Your instinct is right: **device A should be the runtime manager.** It's the thing connected
to the car, it's always present when the system matters, it's the data source, and it's the
natural time base. Making the laptop the centre of the running system would have been wrong.

But split one concept I had conflated:

| | **Owner** (trust root) | **Manager** (runtime) |
|---|---|---|
| Who | You, offline — key held by the laptop tooling | Device A |
| Decides | *Which devices are allowed to exist* | *Which devices are on the network right now* |
| Holds | The signing key | The group key, the roster, the address space |
| Acts | Rarely — when you commission a device | Continuously |
| Needs a UI | Yes | **No** |

**Why the split matters concretely: device A has no display and no buttons, and lives under
the dash.** It cannot run any join ceremony that needs a human to confirm something. If A
were also the trust root, enrolling a new display would mean crawling under the dashboard.

It doesn't have to be. If the joining device presents a **membership certificate signed by
the owner key**, A just verifies the signature. No pairing window, no numeric comparison, no
human present — and no MITM opportunity, because there is no ceremony to attack.

### Commissioning and join

```
Once:      owner keypair generated by the desktop tooling; back it up offline.

Commission (over USB, on the bench — physical possession is the authorisation):
   device generates its own keypair, exports the public key
   tooling issues:  Cert { device_pubkeys, role, grants, network_id, not_after }
                    NOTE: no address. Addresses are leased at join, so device A can
                    resolve collisions and reassign without reissuing certificates.
                    signed by the owner key
   device stores: cert, owner_pubkey, network_id, channel hint

Join (in the car, no human):
   device  -> broadcast:  JoinRequest { cert, nonce }
   A verifies the signature against owner_pubkey, checks not_after and the CRL
   A       -> device:     JoinAccept { leased addr + expiry, group_key,
                                       schema_hash, roster_version, time_base }
   A       -> broadcast:  RosterUpdate
```

A then owns, continuously: the roster, address **leases**, the group key and its rotation,
the schema, and the time base. That's the manager role, and it needs no UI.

**Addresses are leased, never certified.** The certificate carries stable identity — two
distinct public keys (Ed25519 for signing, X25519 for key agreement), role, grants,
network ID, expiry — and **no address**. The address arrives in `JoinAccept` with an expiry
the device must renew; a device that vanishes frees its address. Signing an address into a
certificate would stop device A resolving a collision or reassigning without reissuing the
certificate. **Layouts and every other durable binding use the stable device ID, never the
leased address.**

**Revocation**: the owner signs a CRL; A distributes and enforces it. Without this,
"revoking" a lost display means re-provisioning every device by hand.

**Channel**: fix it at compile time (channel 1) and let A announce it. A device that boots
and hears nothing scans for A's beacon. There is no AP and no association — "the network"
is just `(channel, network_id, group key, roster)`, all of which A owns.

## Capabilities: advertised vs granted

Your point about each device type having a capability list is right, but it needs splitting
in two, and the distinction is load-bearing:

| | `capabilities` in `DeviceInfo` | `grants` in the certificate |
|---|---|---|
| Means | "What I *can* do" | "What I am *allowed* to do" |
| Source | The device says so | The owner signed it |
| Used for | Feature negotiation (D-008) | **Authorization** |
| Trustworthy | No | Yes |

**A device advertising `CAP_CAN_WRITE` proves nothing.** Anyone can claim anything. The
certificate must *grant* it, and device A must *enforce* it:

```
cert.grants for a display:   SUBSCRIBE_RT
cert.grants for device B:    SUBSCRIBE_RT | PUBLISH_CTL | CAN_WRITE_RAW | ECU_FLASH
cert.grants for device D:    SUBSCRIBE_RT | PUBLISH_TPMS
```

A checks `grants` before honouring any request that writes to the vehicle. A display asking
device A to transmit a CAN frame is refused on the grant, not on the role field it claims,
and certainly not on its MAC.

This also gives you least privilege for free: a display compromised by a firmware bug still
cannot ask A to touch the bus, because its certificate never permitted it. And it means
phase-2 flashing authority is a property you *issue* to one device, not a property of being
device B.

## What this changes elsewhere

- **`05-security.md`** described device B as network owner. Superseded: the **owner is the
  offline signing key** (held by the desktop tooling), the **manager is device A**. USB
  commissioning remains the enrolment mechanism, unchanged and still the strongest option.
- **R-05's peer ceiling is no longer a constraint** on fleet size, thanks to addressed
  broadcast.
- **D-010 still holds** — device B keeps the `network_owner`-adjacent responsibilities that
  need a UI (issuing certs, showing the inventory) and can take custody of the owner key in
  phase 3 when it grows a display.
