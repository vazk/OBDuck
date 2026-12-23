# `epoch_store` — the persisted transmit epoch

`docs/14-wire-format.md` and D-045: the `u16` epoch is persisted and incremented **before**
the first protected transmission after every boot. `wire::NonceSequencer` orders the load,
the increment and the store. This component is the store, as a `wire::EpochStore` over one
durable 16-bit cell, and it makes the store's half of that contract checkable:

| Rule | Why |
|---|---|
| The load is tri-state: value, never written, or failed | A failed read taken as "never written" restarts at epoch 1 and reuses every nonce of the first boot under the same key. A failure halts the sequencer for that boot instead |
| A store is read back | A write that never reached flash and one that did look the same from the call. Only a read-back that matches counts as durable |
| The epoch only moves forward | The sequencer never asks to store a lower value; a caller that did would halt rather than reuse nonces |
| Nothing is stored before a load | An unread value is never overwritten blind |

`EpochCell` is the interface so all of this runs on the host. The NVS cell is device-only and
lives in [`epoch_store_nvs`](../epoch_store_nvs).

`epoch_store_test` also drives the reset boundaries the protocol bench exercises on boards:
power lost before the write, during it (the value landed and the acknowledgement did not),
after persisting and before sending, and mid-stream. Across forty such boots no
`(epoch, counter)` pair is issued twice, and over `link_loopback` a reset between persisting and
sending costs one epoch and nothing else: the receiver accepts the next boot and refuses a
frame captured before the reset as a stale epoch.
