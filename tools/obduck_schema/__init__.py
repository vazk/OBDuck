"""OBDuck schema toolchain — host-side library behind `tools/gen_schema.py`.

The single source of truth for the `SignalDictionary` is `schema/signals.yaml`.
Everything a device or the Console consumes is generated from it; nothing is
hand-maintained in parallel (`docs/01-feasibility.md`).

Modules:
    model       load and validate `schema/signals.yaml`
    canonical   canonical serialization and its SHA-256 (the dictionary identity)
    lock        the append-only slot registry and its checks (invariant 7)
    dbc         minimal DBC reader for the `VehicleProfile` passive frames
    obd         standard OBD-II mode-01 single-frame response decoding
    candump     `candump -l` capture reader/writer
    replay      capture -> decode pipeline -> engineering units
    emit_c      `sigdict_generated.h`
    emit_ts     `signals.ts`
    emit_vectors  `schema/testvectors/*.json`
"""

SCHEMA_TOOLCHAIN_VERSION = "1"
