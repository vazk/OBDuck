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

# D-057: the host build compiles a vendored mbedTLS. Its manifest is a statement until
# something executes it, and this is what executes it. A local edit to a vendored file,
# a file added beside them, or a file removed all fail here rather than compiling quietly.
obduck_heading "Vendored mbedTLS manifest"
python3 "${OBDUCK_REPO_ROOT}/tools/ci/check_manifest.py" "${OBDUCK_REPO_ROOT}/lib_firmware/third_party/mbedtls/MANIFEST.sha256"

# D-096: ESP-IDF's SRP6a, vendored byte for byte. Against $IDF_PATH too when it is set.
obduck_heading "Vendored esp_srp manifest"
python3 "${OBDUCK_REPO_ROOT}/tools/vendor_esp_srp.py" --check

obduck_heading "Configure ($(cmake --version | head -1))"
cmake -S "${OBDUCK_REPO_ROOT}/lib_firmware" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Debug

obduck_heading "Build"
cmake --build "${build_dir}" --parallel

# D-096: esp_srp.c logs the setup code and key material at debug level. The srp6a component
# compiles that out; this proves the object it built carries none of it.
obduck_heading "esp_srp compiled without its debug logging"
python3 "${OBDUCK_REPO_ROOT}/tools/ci/check_secret_logging.py" "${build_dir}"

obduck_heading "CTest"
ctest --test-dir "${build_dir}" --output-on-failure
