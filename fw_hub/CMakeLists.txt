# ESP-IDF application: Hub (device A).
#
# Build through the root Makefile: `make firmware-build`.

cmake_minimum_required(VERSION 3.16)

# Shared components live outside the application directory, which is what keeps this app
# thin (see README.md).
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../lib_firmware/components")

# Build only `main` and its dependency closure. Without this every component under
# EXTRA_COMPONENT_DIRS is compiled into the image, including host-test-only links such as
# link_loopback.
#
# `crypto` stays named explicitly. Since step 4b `main` links it through radio_session, which
# protects every RT frame and beacon with it; the name keeps the D-057 device half compiled
# even if that chain changes.
set(COMPONENTS main crypto)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(obduck_hub)
