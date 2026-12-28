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
# D-100: display.proto's GaugeStyle, ValueFont and DisplayUnit must name exactly the styles,
# value fonts and units in schema/gauge_styles/ and schema/gauge_catalogue/.
obduck_heading "check_gauge_enums.py"
python3 "${OBDUCK_REPO_ROOT}/tools/check_gauge_enums.py"

# D-100, GV5: the firmware's and the Console's style tables are generated from style.json and
# committed, so neither build needs the generator. A style.json change without a regeneration
# fails here.
obduck_heading "gen_gauge_styles.py --check"
python3 "${OBDUCK_REPO_ROOT}/tools/gen_gauge_styles.py" --check

# GV7: the Gauge's bitmap fonts are generated from the pinned faces and committed, so the firmware
# builds offline. Without Node the check compares them with style.json and their manifest only,
# and says so; with lv_font_conv and the faces installed it converts them again.
obduck_heading "gen_gauge_fonts.py --check"
python3 "${OBDUCK_REPO_ROOT}/tools/fonts/gen_gauge_fonts.py" --check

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

# R5's codec cutoff: the Console's generated ts-proto output is committed for the same
# reason the nanopb output is - `npm run build` must work with no protoc and no generator.
# Same skip rule: without protoc or an installed ts-proto nothing was checked, and that is
# said out loud rather than passing quietly.
obduck_heading "gen_ts_proto.py --check"
set +e
python3 "${OBDUCK_REPO_ROOT}/tools/gen_ts_proto.py" --check
ts_proto_status=$?
set -e

if [ "${ts_proto_status}" -eq 3 ]; then
    obduck_skip "protoc or ts-proto is unavailable, so app_console/src/protocol/generated/*.ts were not checked for staleness. Run 'npm install' in app_console and install protoc."
elif [ "${ts_proto_status}" -ne 0 ]; then
    exit "${ts_proto_status}"
fi
