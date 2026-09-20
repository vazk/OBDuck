#!/usr/bin/env bash
# CI entry point for the slot append-only rule (PROJECT.md invariant 7: slots are never
# renumbered, never reused; a unit or meaning change is a rename, not an edit).
#
# The rule is enforced by tools/check_slots.py, which belongs to the schema toolchain. This
# wrapper exists so CI and the Makefile have one stable command, and so the job cannot go
# quietly green in either of the two ways it otherwise could:
#
#   * signal dictionary present, checker absent -> FAIL. An unenforced invariant must not
#     look like a passing check.
#   * neither present                           -> SKIP, loudly, with the reason.
#
# Arguments are passed straight through to the checker.

set -euo pipefail

# shellcheck source=tools/ci/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

OBDUCK_STEP_NAME="Slot append-only check"
export OBDUCK_STEP_NAME

checker="${OBDUCK_REPO_ROOT}/tools/check_slots.py"
signals="${OBDUCK_REPO_ROOT}/schema/signals.yaml"

if [ -f "${checker}" ]; then
    obduck_heading "tools/check_slots.py"
    exec python3 "${checker}" "$@"
fi

if [ -f "${signals}" ]; then
    obduck_fail "schema/signals.yaml exists but tools/check_slots.py does not. Invariant 7 is unenforced. Implement the checker; do not remove this job to make CI green."
fi

obduck_skip "schema/signals.yaml does not exist, so there are no slots to check. MVP step 2 owns the signal dictionary and tools/check_slots.py."
