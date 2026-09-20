#!/usr/bin/env bash
# Build or unit-test the Console (app_console).
#
#     tools/ci/console.sh build
#     tools/ci/console.sh test
#     tools/ci/console.sh lint
#
# app_console is owned by the Console work package, not by this script. Until its
# package.json exists this skips loudly rather than passing quietly. If package.json exists
# but the requested npm script does not, that is also a skip with a reason - never a silent
# success.

set -euo pipefail

# shellcheck source=tools/ci/lib.sh
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

mode="${1:-build}"

case "${mode}" in
    build|test|lint) ;;
    *) obduck_fail "usage: console.sh <build|test|lint>" ;;
esac

OBDUCK_STEP_NAME="Console ${mode}"
export OBDUCK_STEP_NAME

console_dir="${OBDUCK_REPO_ROOT}/app_console"
package_json="${console_dir}/package.json"

if [ ! -f "${package_json}" ]; then
    obduck_skip "app_console/package.json does not exist, so the Console ${mode} did not run. rollout/MVP-PLAN.md W0 assigns the Electron + TypeScript scaffold to the Console work package."
    exit 0
fi

has_script() {
    python3 -c "import json,sys; print('yes' if sys.argv[1] in json.load(open(sys.argv[2])).get('scripts', {}) else 'no')" "$1" "${package_json}"
}

install_dependencies() {
    if [ -d "${console_dir}/node_modules" ] && [ "${mode}" != "build" ]; then
        return
    fi

    if [ -f "${console_dir}/package-lock.json" ]; then
        obduck_heading "npm ci"
        ( cd "${console_dir}" && npm ci )
    else
        obduck_warn "app_console has no package-lock.json, so dependency versions are not reproducible. Commit the lockfile."
        obduck_heading "npm install"
        ( cd "${console_dir}" && npm install )
    fi
}

script_name="${mode}"

if [ "$(has_script "${script_name}")" = "no" ]; then
    obduck_skip "app_console/package.json has no '${script_name}' script, so nothing was run. Add one, or change this script if the Console names it differently."
    exit 0
fi

install_dependencies

obduck_heading "npm run ${script_name}"
( cd "${console_dir}" && npm run "${script_name}" )
