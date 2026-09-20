#!/usr/bin/env bash
# Build and run the lib_firmware host unit tests.
#
# This is the verifiable half of the firmware stack: CLAUDE.md requires that protocol and
# transport code build and run on the host against link_loopback. Nothing here needs
# ESP-IDF, a board, or the car.

set -euo pipefail

# shellcheck source=tools/ci/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

OBDUCK_STEP_NAME="Host unit tests"
export OBDUCK_STEP_NAME

build_dir="${OBDUCK_REPO_ROOT}/build/host"

if ! command -v cmake >/dev/null 2>&1; then
    obduck_fail "cmake is not on PATH. versions.json pins a minimum of $(obduck_pin cmake.minimum)."
fi

obduck_heading "Configure ($(cmake --version | head -1))"
cmake -S "${OBDUCK_REPO_ROOT}/lib_firmware" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Debug

obduck_heading "Build"
cmake --build "${build_dir}" --parallel

obduck_heading "CTest"
ctest --test-dir "${build_dir}" --output-on-failure
