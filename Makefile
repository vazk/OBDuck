# OBDuck root command surface.
#
# These targets are the documented way to build and test this repository, and
# .github/workflows/ci.yml invokes these same targets. CI and a developer's laptop run one
# set of commands, not two that drift apart.
#
# Every version these commands depend on is pinned in versions.json. Run `make versions`.
#
# What actually runs where:
#
#   host-test        real, needs only CMake and a C++17 compiler
#   host-sanitize    real, the same host tests under ASan and UBSan; needs a compiler with both
#   schema-validate  real, skips loudly if the generator is missing
#   slot-check       real, fails loudly if a dictionary exists with no checker
#   console-build    real, skips loudly until app_console/package.json exists
#   console-test     real, skips loudly until app_console has a test script
#   console-lint     real, skips loudly until app_console has a lint script
#   firmware-build   needs ESP-IDF; skips loudly when idf.py is not on PATH

SHELL := /bin/bash
.DEFAULT_GOAL := help

CI_DIR := tools/ci

.PHONY: help versions host-test host-sanitize host-clean firmware-build console-build console-test console-lint schema-validate schema-nanopb schema-test slot-check ci clean

help:
	@printf 'OBDuck commands (CI runs these same targets).\n\n'
	@printf '  make host-test         build and run the lib_firmware host unit tests\n'
	@printf '  make host-sanitize     build and run the same host tests under ASan and UBSan\n'
	@printf '  make host-clean        remove the host build directories only\n'
	@printf '  make firmware-build    configure and build fw_hub, fw_gauge, fw_bridge, the shared-component compile check and the protocol bench with ESP-IDF\n'
	@printf '  make console-build     install dependencies and build app_console\n'
	@printf '  make console-test      run the app_console unit tests\n'
	@printf '  make console-lint      run the app_console linter\n'
	@printf '  make schema-validate   check slots, then check generated schema outputs are current\n'
	@printf '  make schema-nanopb     fetch the pinned nanopb and regenerate the .pb.c/.pb.h\n'
	@printf '  make slot-check        slot append-only check on its own (invariant 7)\n'
	@printf '  make schema-test       run the schema toolchain unit tests (tools/run_tests.py)\n'
	@printf '  make versions          print every pinned toolchain version from versions.json\n'
	@printf '  make ci                run everything CI runs, in CI order\n'
	@printf '  make clean             remove all build output\n\n'
	@printf 'Firmware needs ESP-IDF %s; without it, make firmware-build reports SKIPPED and builds nothing.\n' "$$(python3 $(CI_DIR)/read_pin.py esp_idf.version)"

versions:
	@python3 $(CI_DIR)/read_pin.py --list

host-test:
	@bash $(CI_DIR)/host_tests.sh

# The same CTest programs as host-test, built with -fsanitize=address,undefined in
# build/host-sanitize. Undefined behaviour aborts the program, so it fails the test.
host-sanitize:
	@bash $(CI_DIR)/host_sanitize.sh

host-clean:
	@rm -rf build/host build/host-sanitize

firmware-build:
	@bash $(CI_DIR)/build_firmware.sh

console-build:
	@bash $(CI_DIR)/console.sh build

console-test:
	@bash $(CI_DIR)/console.sh test

console-lint:
	@bash $(CI_DIR)/console.sh lint

schema-validate:
	@bash $(CI_DIR)/schema_validate.sh

slot-check:
	@bash $(CI_DIR)/slot_check.sh

# D-059: vendor the runtime at the pinned tag, then regenerate the committed .pb sources
# from it. Needs the network once; after that everything is offline. `make schema-validate`
# only checks these outputs, it never writes them.
schema-nanopb:
	@python3 tools/vendor_nanopb.py
	@python3 tools/gen_nanopb.py

schema-test:
	@python3 tools/run_tests.py

# console-build runs first: its `npm ci` installs the TypeScript compiler and ts-proto that
# schema-test's strict-mode tsc tests and schema-validate's ts-proto staleness check use. Run
# after them on a clean copy, it left both to skip.
ci: console-build host-test host-sanitize schema-test schema-validate console-lint console-test firmware-build

clean:
	@rm -rf build
