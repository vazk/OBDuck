#!/usr/bin/env bash
# Validate schema/ - the slot append-only rule, then the generator's own self-check.
#
# CLAUDE.md: "schema/ is generated from, never edited alongside, its outputs." The check
# that enforces it is a regeneration into a scratch directory compared against what is
# committed. That generator is MVP step 2 work; this script states the contract it must
# satisfy and skips loudly until it exists.
#
# Contract for tools/gen_schema.py, required by this script and by CI:
#
#     python3 tools/gen_schema.py --check
#
#         Regenerates every output from schema/signals.yaml, compares them against the
#         committed outputs, prints each difference, and exits non-zero if any output is
#         stale.
#
# If the generator's interface changes, change this line and the workflow together - do not
# leave CI calling something that no longer exists.

set -euo pipefail

# shellcheck source=tools/ci/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

OBDUCK_STEP_NAME="Schema validation"
export OBDUCK_STEP_NAME

bash "$(dirname "${BASH_SOURCE[0]}")/slot_check.sh"

generator="${OBDUCK_REPO_ROOT}/tools/gen_schema.py"

if [ ! -f "${generator}" ]; then
    obduck_skip "tools/gen_schema.py does not exist, so generated C, TypeScript and test vectors were not checked for staleness. MVP step 2 owns the generator."
    exit 0
fi

obduck_heading "gen_schema.py --check"
python3 "${generator}" --check

# D-059: the vendored nanopb runtime must still be the tag versions.json pins, and the
# committed .pb.c/.pb.h must not be stale. The vendor check is offline and always runs; the
# generation check needs a nanopb generator and skips loudly without one, because a green
# tick that checked nothing is worse than a red one.
obduck_heading "vendor_nanopb.py --check"
python3 "${OBDUCK_REPO_ROOT}/tools/vendor_nanopb.py" --check

obduck_heading "gen_nanopb.py --check"
set +e
python3 "${OBDUCK_REPO_ROOT}/tools/gen_nanopb.py" --check
nanopb_status=$?
set -e

if [ "${nanopb_status}" -eq 3 ]; then
    obduck_skip "no nanopb generator is available, so schema/generated/*.pb.c and *.pb.h were not checked for staleness. Run 'python3 tools/vendor_nanopb.py --fetch' to clone the pinned tag."
elif [ "${nanopb_status}" -ne 0 ]; then
    exit "${nanopb_status}"
fi
