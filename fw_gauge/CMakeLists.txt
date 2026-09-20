# ESP-IDF application: Gauge (device C).
#
# Compiles and links for esp32s3 with ESP-IDF v5.5.5. No board has ever run the result -
# there is no ESP32-S3 attached to the machine this was built on - so "it builds" is the
# whole of what that proves.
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
# `main` requires `gauge_ui` (MVP-PLAN.md step 3), which requires `wire` and `crypto`, so
# all three are now compiled AND linked into this image rather than merely compiled.
#
# `crypto` stays named explicitly anyway. It is what keeps the D-057 device half honest if
# the dependency chain above it ever changes: a device half that no build compiles is an
# assertion, not a fact.
set(COMPONENTS main crypto)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(obduck_gauge)
