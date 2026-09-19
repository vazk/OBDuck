# Archived analysis

These documents are **superseded**. They are kept because the reasoning in them is still
worth reading, not because they describe the system.

Current state is [`../../PROJECT.md`](../../PROJECT.md),
[`../12-system-overview.md`](../12-system-overview.md) and the normative
[`../14-wire-format.md`](../14-wire-format.md).

| | Superseded by | Why |
|---|---|---|
| `02-architecture.md` | `12-system-overview.md` | Described device B as network owner and a UART display chain. The layering rationale survives in the overview. |
| `04-protocol.md` | `14-wire-format.md` | Its byte layouts were wrong: a header whose fields didn't sum to its stated size, a nonce naming an untransmitted counter, a 32-bit µs timestamp wrapping at 71 minutes. The *serialization* reasoning survives in the overview §6. |
| `06-daisy-chain.md` | D-022 | The wired display bus is deferred; every display runs ESP-NOW. Retained for when RF testing justifies revisiting a wired fallback — and as a record of the POS bug (an unpowered intermediate node makes everything downstream elect itself head). |
