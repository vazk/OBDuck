# ESP-IDF application: Hub (device A).
#
# UNVERIFIED. ESP-IDF is not installed on the machine this file was written on, so this
# project has never been configured or compiled. It is written to the ESP-IDF 5.x project
# layout; treat the first real `idf.py build` as the thing that proves it.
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
# `crypto` is named explicitly because `main` does not use it yet and would otherwise not
# compile it. D-057 puts the same mbedTLS backend on the host and the device, and a device
# half that no build ever compiles is an assertion, not a fact. Nothing links it, so
# --gc-sections keeps it out of the image; this costs a compile, not flash.
set(COMPONENTS main crypto)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(obduck_hub)
