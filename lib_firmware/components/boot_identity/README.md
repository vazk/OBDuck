# `boot_identity` — the command target's `boot_nonce`

D-045, and normative in
[`../../../docs/14-wire-format.md`](../../../docs/14-wire-format.md) §
*`epoch` and `boot_nonce` are independent*.

Two mechanisms, two different replay windows, **not derived from each other**:

| | Belongs to | Persisted | Closes |
|---|---|---|---|
| `epoch` | the **sender** | yes, in NVS | AEAD nonce reuse. Lives in [`wire`](../wire) |
| `boot_nonce` | the command **target** | no | Commands captured before the target rebooted |

The distinction is load-bearing because a command sender can remain powered while the Hub
reboots. The sender's epoch and counter can be perfectly fresh at the transport layer while
the command it carries names a Hub boot that no longer exists. In MVP the Hub is the command
target; it publishes the value in `StatusBeacon` and pairwise `GetStatus`.

## The validation order is the specification's

`CommandTarget::evaluate()` applies these in this sequence, and
[`test/boot_identity_test.cpp`](test/boot_identity_test.cpp) pins the order rather than only
the outcomes:

1. **Fault.** "If secure random generation fails, the target reports a fault and accepts no
   state-changing command." `GetStatus` is refused too — the value it exists to hand back does
   not exist, and answering with zeros would look like a valid nonce.
2. **The `GetStatus` exception.** It is harmless, so it MAY carry sixteen zero bytes when the
   caller does not yet know the current value. **No other command accepts the zero/wildcard
   value.**
3. **The nonce match, *before* request-ID lookup or mutation.** An implementation that looked
   the ID up first would answer `ACCEPT_CACHED_RESULT` to a pre-reboot capture and tell the
   attacker their request had run. The test sets up exactly that cached entry and requires
   `REJECT_STALE_BOOT_NONCE`.
4. **The duplicate-result cache**, scoped to `(sender_id, boot_nonce, request_id)` and cleared
   at boot.

`sender_id` is the sender's stable 16-byte device ID — `17-mvp-usb-protocol.md`: "The direct
Console uses its provisioned manager ID as `sender_id`" — never a logical address, which is
roster routing and is reassignable.

An all-zero value is refused as an *identity*: it would make the wildcard indistinguishable
from the real nonce, so every command would look current.

## What is deliberately not here

**Permissions.** Invariant 6 and D-048 say a Gauge is refused a Hub mutation even with valid
pairwise authentication and the current nonce. That is wire-format vector **class 9** and
`MVP-PLAN.md` **step 7**, and pulling it forward into G1 would be inventing the authority
model early. The seam is `CommandClass` plus the caller's own permission check, which runs
*alongside* these rules, not instead of them.

## Cache bounds

`RESULT_CACHE_ENTRIES` fixed entries, no allocation, oldest-first replacement. A displaced
entry costs a retry its cached answer; it never causes a double apply, because acceptance
still requires the current boot nonce and a matching request ID. A `GetStatus` never enters
the cache — it is non-mutating, so there is nothing to make idempotent.
