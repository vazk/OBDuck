#!/usr/bin/env bash
# Shared helpers for the tools/ci scripts.
#
# Skips are loud on purpose. A CI job that goes green because a prerequisite was missing is
# worse than one that goes red: it reports that something was checked when nothing was.
# Every skip prints a reason, raises a GitHub annotation, and writes a block into the job
# summary.

OBDUCK_REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
export OBDUCK_REPO_ROOT

obduck_heading() {
    printf '\n== %s ==\n' "$1"
}

obduck_skip() {
    printf 'SKIPPED: %s\n' "$1"

    if [ -n "${GITHUB_ACTIONS:-}" ]; then
        printf '::warning title=OBDuck step skipped::%s\n' "$1"

        if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
            printf '### SKIPPED - %s\n\n%s\n\n' "${OBDUCK_STEP_NAME:-$(basename "$0")}" "$1" >> "$GITHUB_STEP_SUMMARY"
        fi
    fi
}

obduck_warn() {
    printf 'WARNING: %s\n' "$1"

    if [ -n "${GITHUB_ACTIONS:-}" ]; then
        printf '::warning title=OBDuck warning::%s\n' "$1"
    fi
}

obduck_fail() {
    printf 'ERROR: %s\n' "$1"

    if [ -n "${GITHUB_ACTIONS:-}" ]; then
        printf '::error title=OBDuck failure::%s\n' "$1"
    fi

    exit 1
}

# Reads one pinned value out of versions.json. Never hard-code a version in a script.
obduck_pin() {
    python3 "${OBDUCK_REPO_ROOT}/tools/ci/read_pin.py" "$1"
}
