# Component: nanopb - the vendored protobuf runtime, plus this repository's generated
# message definitions.
#
# Dual-build: ESP-IDF first, then the host build. The source list appears once so the two
# builds cannot drift, which is the property D-059 asks for - "host and device compiling
# byte-identical code".
#
# What is in here, and what is not:
#
#   include/, src/   VENDORED. Upstream nanopb at the tag versions.json pins, byte for byte.
#                    Never edited in place. VENDOR.json records a SHA-256 per file and
#                    `python3 tools/vendor_nanopb.py --check` verifies them offline.
#   schema/generated GENERATED. The *.pb.c and *.pb.h come from tools/gen_nanopb.py and
#                    are committed; `tools/gen_nanopb.py --check` fails when they are stale.
#
# Neither kind is hand-written, so neither is held to this repository's -Werror. OBDuck code
# is; third-party and generated code is held to its own upstream standard. That is what the
# SYSTEM include directories and the separate library below are for - without them a
# pedantic warning in a file nobody here authored fails the build.

set(OBDUCK_NANOPB_SOURCES
    "src/pb_common.c"
    "src/pb_encode.c"
    "src/pb_decode.c"
)

# Generated from schema/control.proto, schema/display.proto, schema/usb.proto,
# schema/provisioning.proto and schema/admin.proto. They live beside the schema they are generated from, not beside
# the runtime that encodes them.
#
# CMAKE_CURRENT_LIST_DIR, not CMAKE_CURRENT_SOURCE_DIR: ESP-IDF evaluates every component's
# CMakeLists a first time to collect requirements, and in that pass CMAKE_CURRENT_SOURCE_DIR
# is the application's build directory rather than this component's.
set(OBDUCK_NANOPB_GENERATED_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../schema/generated")

set(OBDUCK_NANOPB_GENERATED_SOURCES
    "${OBDUCK_NANOPB_GENERATED_DIR}/control.pb.c"
    "${OBDUCK_NANOPB_GENERATED_DIR}/display.pb.c"
    "${OBDUCK_NANOPB_GENERATED_DIR}/usb.pb.c"
    "${OBDUCK_NANOPB_GENERATED_DIR}/provisioning.pb.c"
    "${OBDUCK_NANOPB_GENERATED_DIR}/admin.pb.c"
)

foreach(generated_source ${OBDUCK_NANOPB_GENERATED_SOURCES})
    if(NOT EXISTS "${generated_source}")
        message(FATAL_ERROR
            "${generated_source} is missing. It is generated and committed: run "
            "'python3 tools/gen_nanopb.py'. Do not hand-write it.")
    endif()
endforeach()

if(ESP_PLATFORM)
    idf_component_register(
        SRCS ${OBDUCK_NANOPB_SOURCES} ${OBDUCK_NANOPB_GENERATED_SOURCES}
        INCLUDE_DIRS "include" "${OBDUCK_NANOPB_GENERATED_DIR}"
    )
    # PB_ENABLE_MALLOC is off by default and stays off. Every bytes, string and repeated
    # field is bounded in schema/*.options, so decoding allocates nothing - an RT-path
    # requirement, not a preference (docs/14-wire-format.md).
    target_compile_definitions(${COMPONENT_LIB} PUBLIC PB_NO_ERRMSG=0)
    return()
endif()

# --------------------------------------------------------------------------------------
# Host build only, from here down.
# --------------------------------------------------------------------------------------

# The host build root declares CXX only, and nanopb is C.
enable_language(C)

add_library(obduck_nanopb STATIC
    ${OBDUCK_NANOPB_SOURCES}
    ${OBDUCK_NANOPB_GENERATED_SOURCES}
)
target_compile_features(obduck_nanopb PRIVATE c_std_11)

# SYSTEM, so neither the vendored runtime's headers nor the generated headers can fail this
# repository's -Werror when a consumer includes them.
target_include_directories(obduck_nanopb SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${OBDUCK_NANOPB_GENERATED_DIR}"
)
target_compile_definitions(obduck_nanopb PUBLIC PB_NO_ERRMSG=0)

obduck_add_host_test(nanopb_runtime_test
    SOURCES test/nanopb_runtime_test.cpp
    LIBRARIES obduck_nanopb
)
