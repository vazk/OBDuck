# `bench_core` — the protocol bench's logic

Test equipment. Everything the bench firmware decides, in a form the host can test; the
firmware in `../../firmware` is the radio, NVS, tasks and USB around it. See
[`../../README.md`](../../README.md) for what the bench is and how to run it.

| Header | What | Tested by |
|---|---|---|
| `bench.hpp` | The bench's addresses, dictionary binding and declared groups; role A's shapes; the deterministic values and ages role B recomputes from each frame's `t_us` | `bench_core_test` |
| `fault_link.hpp` | Role A's transmit faults as a `Link` around the real one: drop, corrupt, duplicate, replay, stale epoch. Every frame on the air is one the session sealed under a nonce it issued once | `bench_core_test`, over `link_loopback` and the real session |
| `validator.hpp` | Role B's checks: binding, structure, every value and age, the cross-plane counter sequence, inter-arrival, per-group freshness and stale timing, the beacons byte for byte and their cadence, refusals, and the channel tally | `bench_validator_test` |
| `records.hpp` | The `OBB1` line format `bench.py` parses | `bench_core_test` pins the text |
| `ring.hpp` | The single-producer ring between the receive path and the USB writer | `bench_core_test` |
| `microbench.hpp` | The codec and protected-packet microbenchmarks, with a round-trip check on every iteration | `bench_core_test` |
| `command.hpp` | The console commands | `bench_core_test` |
| `vector_corpus.hpp` | The committed vectors as tables, and the runner both boards run at boot | `bench_corpus_test` |

The vector tables are generated at build time from `schema/testvectors/` by
[`../../gen_vectors.py`](../../gen_vectors.py) into the build directory, for the host build
and the ESP-IDF build alike. Nothing generated is committed, so the boards and the host run
exactly the JSON files. `bench_corpus_test` checks that the tables hold every case the files
hold, so a generator that dropped cases could not pass vacuously.
