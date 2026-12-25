"""Generators for the committed V1 wire-format vectors (D-096, D-097).

Each `gen_*.py` here writes one or more files under `schema/testvectors/` and has a `--check`
mode that rebuilds them in memory and fails on any difference. `make schema-test` runs every
`--check` (tools/tests/test_v1_vectors.py), so a committed vector file can never drift from the
generator that made it, and the generator can never be lost again.
"""
