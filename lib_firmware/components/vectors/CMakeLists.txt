# Component: vectors - host-test support for reading the committed test vectors.
#
# It lives under components/ because that is where lib_firmware/README.md puts shared code
# and because several components' tests need it. It is NOT firmware: it allocates, it reads
# files, and no application may put it in its REQUIRES. fw_hub and fw_gauge set
# `COMPONENTS main`, which already keeps it out of the image; the empty registration below
# keeps it out of an ESP-IDF build even if someone widens that.
#
# The alternative - copying each vector's expected bytes into C++ - was rejected: the copy
# and the committed file drift, and docs/14-wire-format.md makes the file the specification.

if(ESP_PLATFORM)
    idf_component_register()
    return()
endif()

obduck_host_library(obduck_vectors
    src/hex.cpp
    src/json.cpp
    src/vector_file.cpp
)

# One definition, set once, so no test hard-codes a relative path and a test binary run from
# any working directory finds the same committed files.
get_filename_component(OBDUCK_TESTVECTORS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../schema/testvectors" ABSOLUTE)

if(NOT EXISTS "${OBDUCK_TESTVECTORS_DIR}")
    message(FATAL_ERROR "schema/testvectors/ not found at ${OBDUCK_TESTVECTORS_DIR}")
endif()

target_compile_definitions(obduck_vectors
    PUBLIC "OBDUCK_TESTVECTORS_DIR=\"${OBDUCK_TESTVECTORS_DIR}\""
)

obduck_add_host_test(vectors_test
    SOURCES test/vectors_test.cpp
    LIBRARIES obduck_vectors
)
