#!/usr/bin/env bash
# Build and run the lib_firmware host unit tests under AddressSanitizer and
# UndefinedBehaviorSanitizer.
#
# The same CTest programs as tools/ci/host_tests.sh, in their own build directory so the two
# builds never share a cache. UB aborts the program (-fno-sanitize-recover=undefined), so a
# sanitizer finding is a failed test, not a line in a log. This pass exists because fuzzing
# found an out-of-range enum read that the plain host build ran through silently.

set -euo pipefail

# shellcheck source=tools/ci/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

OBDUCK_STEP_NAME="Host unit tests (ASan + UBSan)"
export OBDUCK_STEP_NAME

build_dir="${OBDUCK_REPO_ROOT}/build/host-sanitize"

if ! command -v cmake >/dev/null 2>&1; then
    obduck_fail "cmake is not on PATH. versions.json pins a minimum of $(obduck_pin cmake.minimum)."
fi

# The first report ends the program with a failing status. These are the defaults, spelled
# out so that a developer's own ASAN_OPTIONS or UBSAN_OPTIONS cannot quietly relax them: the
# script's settings come last and win. On Linux, ASan's leak checker also runs at exit.
export ASAN_OPTIONS="${ASAN_OPTIONS:+${ASAN_OPTIONS}:}halt_on_error=1"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:+${UBSAN_OPTIONS}:}halt_on_error=1:print_stacktrace=1"

obduck_heading "Configure ($(cmake --version | head -1), sanitizers on)"
cmake -S "${OBDUCK_REPO_ROOT}/lib_firmware" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Debug -DOBDUCK_HOST_SANITIZE=ON

obduck_heading "Build"
cmake --build "${build_dir}" --parallel

obduck_heading "CTest"
ctest --test-dir "${build_dir}" --output-on-failure --parallel "$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"
