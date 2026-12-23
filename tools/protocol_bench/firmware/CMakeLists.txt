# ESP-IDF application: the protocol bench (rollout/PROTOCOL-BENCH.md, MVP-PLAN.md step 4).
#
# TEST EQUIPMENT, NOT A PRODUCT. One application, two build-time roles: sdkconfig.role_a for
# board 1 (the Hub candidate, which publishes) and sdkconfig.role_b for board 2 (the future
# Bridge, which receives and reports). tools/protocol_bench/README.md has the commands.
#
# It finds the shared components in lib_firmware/components and its own in
# tools/protocol_bench/components. The products search lib_firmware/components only, which is
# why bench_core, and the test keys it carries, can never reach a product image (D-060).

cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/../../../lib_firmware/components"
    "${CMAKE_CURRENT_LIST_DIR}/../components"
)

# Only main and its dependency closure: link_loopback and the host-test support stay out.
set(COMPONENTS main)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(obduck_protocol_bench)
