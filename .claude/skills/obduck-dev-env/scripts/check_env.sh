#!/usr/bin/env bash
#
# OBDuck development environment check.
#
# Reports every toolchain component this repository needs, grouped by what it
# actually blocks. Exits non-zero when a required component is missing so CI and
# setup scripts can gate on it.
#
# Host work (protocol, transport, schema, Console) does not need ESP-IDF. Only
# the fw_hub and fw_gauge device targets do. The grouping below exists so a
# missing SDK does not look like a blocked repository when it is not.

set -uo pipefail

GREEN=$'\033[32m'
RED=$'\033[31m'
YELLOW=$'\033[33m'
DIM=$'\033[2m'
RESET=$'\033[0m'

missing_required=0
missing_firmware=0
missing_names=""

print_heading() {
    printf '\n%s\n' "$1"
    printf '%s\n' "$(printf '%*s' "${#1}" '' | tr ' ' '-')"
}

# report <label> <required|firmware|optional> <version-or-empty> <hint>
report() {
    local label=$1 tier=$2 version=$3 hint=$4

    if [ -n "$version" ]; then
        printf '  %sPRESENT%s  %-22s %s\n' "$GREEN" "$RESET" "$label" "$version"
        return
    fi

    case "$tier" in
        required)
            printf '  %sMISSING%s  %-22s %s\n' "$RED" "$RESET" "$label" "$hint"
            missing_required=$((missing_required + 1))
            missing_names="${missing_names:+$missing_names, }$label"
            ;;
        firmware)
            printf '  %sMISSING%s  %-22s %s\n' "$YELLOW" "$RESET" "$label" "$hint"
            missing_firmware=$((missing_firmware + 1))
            ;;
        *)
            printf '  %s   --   %s  %-22s %s\n' "$DIM" "$RESET" "$label" "$hint"
            ;;
    esac
}

first_line() {
    "$@" 2>/dev/null | head -1
}

repo_root() {
    git rev-parse --show-toplevel 2>/dev/null || pwd
}

printf '%s\n' "OBDuck environment check"
printf '%s%s%s\n' "$DIM" "$(date '+%Y-%m-%d %H:%M')  $(uname -s) $(uname -m)" "$RESET"

print_heading "Host C/C++ — lib_firmware tests, link_loopback"

if command -v cc >/dev/null 2>&1; then
    report "C/C++ compiler" required "$(first_line cc --version)" ""
else
    report "C/C++ compiler" required "" "macOS: xcode-select --install"
fi

if command -v cmake >/dev/null 2>&1; then
    report "CMake" required "$(first_line cmake --version)" ""
else
    report "CMake" required "" "brew install cmake  (ESP-IDF needs 3.16+)"
fi

if command -v ninja >/dev/null 2>&1; then
    report "Ninja" optional "$(first_line ninja --version)" ""
else
    report "Ninja" optional "" "brew install ninja  (faster builds; not required)"
fi

print_heading "Python — tools/gen_schema.py, ESP-IDF installer"

if command -v python3 >/dev/null 2>&1; then
    report "Python 3" required "$(first_line python3 --version)" ""
else
    report "Python 3" required "" "brew install python@3.12  (3.9+ required)"
fi

if command -v protoc >/dev/null 2>&1; then
    report "protoc" required "$(first_line protoc --version)" ""
else
    report "protoc" required "" "brew install protobuf"
fi

if python3 -c "import grpc_tools" >/dev/null 2>&1 || command -v nanopb_generator.py >/dev/null 2>&1 || python3 -c "import nanopb" >/dev/null 2>&1; then
    report "nanopb generator" required "found" ""
else
    report "nanopb generator" required "" "pip install nanopb  (protoc alone is not enough)"
fi

print_heading "Node — app_console"

if command -v node >/dev/null 2>&1; then
    report "Node" required "$(first_line node --version)" ""
else
    report "Node" required "" "Install Node 18+ (nvm recommended)"
fi

if command -v npm >/dev/null 2>&1; then
    report "npm" required "$(first_line npm --version)" ""
else
    report "npm" required "" "Ships with Node"
fi

print_heading "ESP-IDF — fw_hub and fw_gauge only"

if command -v idf.py >/dev/null 2>&1; then
    report "idf.py" firmware "$(first_line idf.py --version)" ""
elif [ -n "${IDF_PATH:-}" ]; then
    report "idf.py" firmware "" "IDF_PATH set but idf.py not on PATH — run: . \$IDF_PATH/export.sh"
elif [ -d "$HOME/esp/esp-idf" ]; then
    report "idf.py" firmware "" "Installed but not sourced — run: . \$HOME/esp/esp-idf/export.sh"
else
    report "idf.py" firmware "" "Not installed — see the skill's ESP-IDF section"
fi

if [ -n "${IDF_PATH:-}" ]; then
    report "IDF_PATH" firmware "$IDF_PATH" ""
else
    report "IDF_PATH" firmware "" "Unset. export.sh must be sourced in EVERY shell"
fi

print_heading "Repository"

root=$(repo_root)
pin_file=""
for candidate in "$root/versions.json" "$root/versions.env" "$root/toolchain.lock" "$root/.tool-versions"; do
    if [ -f "$candidate" ]; then
        pin_file=$candidate
        break
    fi
done

if [ -n "$pin_file" ]; then
    report "Version pin file" required "${pin_file#"$root"/}" ""
else
    report "Version pin file" optional "" "Not found — PROTOCOL-BENCH.md requires pinned versions"
fi

printf '\n'

if [ "$missing_required" -gt 0 ]; then
    printf '%sINCOMPLETE%s  %d required component(s) missing: %s\n' "$RED" "$RESET" "$missing_required" "$missing_names"
    printf '%sOnly the work that depends on those is blocked — check the grouping above before assuming the repository cannot build.%s\n' "$DIM" "$RESET"
elif [ "$missing_firmware" -gt 0 ]; then
    printf '%sHOST OK%s  Everything needed for host tests, schema work, and the Console is present.\n' "$GREEN" "$RESET"
    printf '%sFirmware targets (fw_hub, fw_gauge) are blocked until ESP-IDF is installed and sourced.%s\n' "$YELLOW" "$RESET"
    printf '%sThis is not a blocked repository — protocol and transport work is host-testable by design.%s\n' "$DIM" "$RESET"
else
    printf '%sALL OK%s  Host, schema, Console, and firmware toolchains are all available.\n' "$GREEN" "$RESET"
fi

printf '\n'

if [ "$missing_required" -gt 0 ]; then
    exit 1
fi
exit 0
