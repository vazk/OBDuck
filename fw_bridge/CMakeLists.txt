# ESP-IDF application: the receive-only Bridge (device B, MVP-PLAN.md step 4b, D-069).
#
# Build through the root Makefile: `make firmware-build`.

cmake_minimum_required(VERSION 3.16)

# Shared components live outside the application directory, which is what keeps this app
# thin (see README.md).
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../lib_firmware/components")

# Build only `main` and its dependency closure, so link_loopback, the host-test support and
# every send-side component stay out. `crypto` is named for the same reason as in fw_hub: it
# is what opens every frame, and the D-057 device half must stay compiled.
set(COMPONENTS main crypto)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(obduck_bridge)
