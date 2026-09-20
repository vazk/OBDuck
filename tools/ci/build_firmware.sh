#!/usr/bin/env bash
# Configure and build the two MVP firmware applications with ESP-IDF, then the compile
# check in tools/ci/idf_compile_check, which requires every shippable shared component.
# The products compile only their own dependency closures, so without the check a shared
# component can be host-clean and never compiled for esp32s3 while both products stay green.
#
# fw_bridge is deliberately absent: rollout/MVP.md lists "no device B" as an explicit MVP
# non-goal and fw_bridge/ exists to settle naming, not to be built.
#
# When ESP-IDF is missing this script SKIPS loudly and exits 0, so a developer without the
# toolchain is not blocked - but the skip is printed, annotated and written into the CI job
# summary. A green run that contains that skip has not compiled any firmware.

set -euo pipefail

# shellcheck source=tools/ci/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

OBDUCK_STEP_NAME="Firmware compile"
export OBDUCK_STEP_NAME

pinned_version="$(obduck_pin esp_idf.version)"
pinned_target="$(obduck_pin esp_idf.target)"

if ! command -v idf.py >/dev/null 2>&1; then
    obduck_skip "ESP-IDF ${pinned_version} is not installed (no idf.py on PATH). fw_hub and fw_gauge were NOT compiled, and nothing in this run says they build. Install the pinned ESP-IDF and re-run 'make firmware-build'."
    exit 0
fi

reported_version="$(idf.py --version 2>/dev/null | head -1 || true)"

case "${reported_version}" in
    *"${pinned_version}"*)
        printf 'ESP-IDF %s matches the pin in versions.json\n' "${reported_version}"
        ;;
    *)
        mismatch="ESP-IDF version mismatch: versions.json pins ${pinned_version}, this environment reports '${reported_version}'."
        if [ -n "${GITHUB_ACTIONS:-}" ]; then
            obduck_fail "${mismatch} CI must build the pinned version - fix the workflow or the pin, not this check."
        fi
        obduck_warn "${mismatch} The build below does not prove the pinned version works."
        ;;
esac

for application in fw_hub fw_gauge tools/ci/idf_compile_check; do
    build_name="$(basename "${application}")"
    obduck_heading "idf.py build ${application} (target ${pinned_target})"
    idf.py -C "${OBDUCK_REPO_ROOT}/${application}" -B "${OBDUCK_REPO_ROOT}/build/${build_name}" -DIDF_TARGET="${pinned_target}" build
done
