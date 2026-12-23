# ESP-IDF compile check for every shippable shared component.
#
# The two product applications compile only their own dependency closures: fw_hub reaches
# link, crypto, can, slcan and can_twai; fw_gauge reaches link, crypto, wire and gauge_ui.
# usb_protocol, nanopb, beacon, boot_identity and pair_keys are therefore not compiled by the
# target toolchain in either product build, and host-clean code could stop compiling for
# esp32s3 while both products stayed green. This application exists so that cannot happen: its `main` requires
# every component that will ever ship, and tools/ci/build_firmware.sh builds it alongside the
# products.
#
# It is CI equipment, not a product. Nothing here is flashed and no board runs it.

cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../../lib_firmware/components")

# Only main and its dependency closure. The closure is the point: main/CMakeLists.txt lists
# the shippable components, and host-test-only components such as link_loopback and vectors
# stay out.
set(COMPONENTS main)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(obduck_compile_check)
