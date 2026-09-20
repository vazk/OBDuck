# `pair_keys` — one pair root in, four purposes out

D-044, and normative in
[`../../../docs/14-wire-format.md`](../../../docs/14-wire-format.md) §
*MVP/V1 private-fleet pairwise key separation — frozen*.

Provisioning gives each A/B, A/C or B/C edge **one independent 32-byte random pair root**.
That root never encrypts a packet and is never reused on another edge. Everything the edge
needs comes out of RFC 5869 HKDF-SHA-256 under independently labelled expands:

| Output | Size | Direction |
|---|---:|---|
| `ctl(sender, receiver)` | 32 B | per direction |
| `espnow_lmk` | 16 B | shared by the edge |
| `join_proof(prover, verifier)` | 32 B | per direction |

## The four ways to get this wrong

The specification lists them, so the API is shaped to make each one hard:

- **Slicing one large output into these purposes** — there is no function that returns more
  than one key.
- **Omitting Extract** — `PairContext::begin()` always runs it. There is no way to reach an
  expand without one.
- **Substituting a zero salt** — the salt is computed inside `begin()` from the label, the
  project ID and both canonical peer IDs. A caller cannot supply one.
- **Using a human-readable UUID representation** — every ID is a `std::array<uint8_t, 16>`.
  There is no string anywhere in the interface.

Two more the interface enforces: equal device IDs are refused (`EQUAL_DEVICE_IDS`), and a
device that is not one of the pair's two members cannot be named as a sender, receiver, prover
or verifier (`PEER_NOT_IN_PAIR`).

Peer IDs are sorted by **unsigned** lexicographic byte order, so both ends of an edge derive
the same values. `compare_device_ids()` uses `memcmp` for exactly that reason — a signed
comparison sorts `0x80` below `0x7f` and would give the two ends different canonical
orderings for half of all random IDs.

## Proof

[`test/pair_keys_test.cpp`](test/pair_keys_test.cpp) reads
[`../../../schema/testvectors/pair_root_kdf_v1.json`](../../../schema/testvectors/pair_root_kdf_v1.json)
— frozen by D-044 and independently recomputed from the specification — and reproduces all
seven expected values: salt, PRK, both CTL directions, the LMK, and both join-proof
directions. It also asserts the **label strings themselves**, not only the digests they
produce, because a drifting label changes every derived key silently.

`PairContext` holds key material and wipes it in its destructor. It is non-copyable.
