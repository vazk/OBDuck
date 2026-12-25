#!/usr/bin/env bash
# Configure and build the three MVP firmware applications with ESP-IDF - the Hub, the Gauge and
# the receive-only Bridge - then the compile check in tools/ci/idf_compile_check, which
# requires every shippable shared component, then both roles of the protocol bench.
# The products compile only their own dependency closures, so without the check a shared
# component can be host-clean and never compiled for esp32s3 while the products stay green.
#
# The Bridge has no radio send path (D-069, MVP-PLAN.md step 4b). After it builds, its linked
# image is checked for the functions that put a frame on the air; finding one fails the build.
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
    obduck_skip "ESP-IDF ${pinned_version} is not installed (no idf.py on PATH). fw_hub, fw_gauge, fw_bridge, the compile check and the protocol bench were NOT compiled, and nothing in this run says they build. Install the pinned ESP-IDF and re-run 'make firmware-build'."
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

# Each build keeps its sdkconfig in its own build directory, as the bench's do, and deletes it
# before configuring, so every build generates it again from sdkconfig.defaults. An sdkconfig
# from an earlier configure, in the source directory or the build directory, outlives every
# later change to sdkconfig.defaults and silently wins over it: that built a Hub with
# ESP-IDF's 7 encrypted peers and a Gauge whose Wi-Fi took internal RAM the display needs.
# hub_radio.cpp and gauge_radio.cpp refuse to compile with either value wrong. Nothing is
# configured by hand here: a setting a build needs belongs in its sdkconfig.defaults.
for application in fw_hub fw_gauge fw_bridge tools/ci/idf_compile_check; do
    build_name="$(basename "${application}")"
    build_dir="${OBDUCK_REPO_ROOT}/build/${build_name}"
    if [ -f "${OBDUCK_REPO_ROOT}/${application}/sdkconfig" ]; then
        obduck_warn "${application}/sdkconfig exists and is ignored: this build uses ${build_dir}/sdkconfig. Delete it."
    fi
    obduck_heading "idf.py build ${application} (target ${pinned_target})"
    rm -f "${build_dir}/sdkconfig"
    idf.py -C "${OBDUCK_REPO_ROOT}/${application}" -B "${build_dir}" -DSDKCONFIG="${build_dir}/sdkconfig" -DIDF_TARGET="${pinned_target}" build
done

# D-069: the Bridge transmits nothing on the radio. Its link (link_espnow's
# EspNowReceiveLink) has no call to esp_now_send, so the linker leaves every transmit entry
# point out of the image; one appearing here means something reached a send.
obduck_heading "fw_bridge has no radio transmit path"
bridge_elf="${OBDUCK_REPO_ROOT}/build/fw_bridge/obduck_bridge.elf"
nm_tool="xtensa-${pinned_target}-elf-nm"
if ! command -v "${nm_tool}" >/dev/null 2>&1; then
    obduck_fail "${nm_tool} is not on PATH, so fw_bridge's image could not be checked for a radio transmit path."
fi
transmit_symbols="$("${nm_tool}" "${bridge_elf}" | awk '$3 == "esp_now_send" || $3 == "esp_wifi_80211_tx" || $3 == "esp_now_add_peer" || $3 == "esp_wifi_scan_start" || $3 == "esp_wifi_connect" { print $3 }')"
if [ -n "${transmit_symbols}" ]; then
    obduck_fail "fw_bridge links a radio transmit path (${transmit_symbols//$'\n'/, }). The receive-only Bridge must not (D-069)."
fi
printf 'fw_bridge links none of esp_now_send, esp_wifi_80211_tx, esp_now_add_peer, esp_wifi_scan_start, esp_wifi_connect\n'

# D-096: esp_srp.c logs the setup code and key material at debug level. The compile check
# builds the srp6a component with LOG_LOCAL_LEVEL at INFO; its object must carry none of it.
obduck_heading "esp_srp compiled without its debug logging"
python3 "${OBDUCK_REPO_ROOT}/tools/ci/check_secret_logging.py" "${OBDUCK_REPO_ROOT}/build/idf_compile_check" || obduck_fail "esp_srp was compiled with its debug logging (D-096)."

# The protocol bench (MVP-PLAN.md step 4): test equipment, one application with a build-time
# role. Both roles are built because both are flashed, into the directories
# tools/flash_board.py and tools/protocol_bench/README.md name. Each build keeps its own
# sdkconfig in its build directory, so the two never share one, and deletes it first, as above.
bench_app="${OBDUCK_REPO_ROOT}/tools/protocol_bench/firmware"
for role in a b; do
    bench_build="${OBDUCK_REPO_ROOT}/build/protocol_bench_${role}"
    obduck_heading "idf.py build tools/protocol_bench/firmware, role ${role} (target ${pinned_target})"
    rm -f "${bench_build}/sdkconfig"
    idf.py -C "${bench_app}" -B "${bench_build}" -DSDKCONFIG="${bench_build}/sdkconfig" "-DSDKCONFIG_DEFAULTS=${bench_app}/sdkconfig.defaults;${bench_app}/sdkconfig.role_${role}" -DIDF_TARGET="${pinned_target}" build
done

# D-060: no build contains key material. Searched here, against the images just built: the real
# project keys (every Console secrets file under ~/.obduck) in the tracked tree, its history and
# every image, and the test vectors' keys in the product images. It prints no key.
obduck_heading "No key material in the tree, its history or the firmware images (D-060)"
python3 "${OBDUCK_REPO_ROOT}/tools/check_key_material.py" --require-images || obduck_fail "Key material was found. See the FOUND lines above (D-060)."
