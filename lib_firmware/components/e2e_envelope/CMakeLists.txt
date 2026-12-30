# Component: e2e_envelope - the V1 end-to-end envelope (D-097, D-098): its 52-byte header, the
# seal and the open, the checks a target makes before an envelope opens, the plain refusal, the
# one-use challenge table, and the D-044-style key schedule both purposes share. The Hub's class
# 10 (hub_admin) and a Gauge's class 11 (gauge_management) are built on it; the Bridge links
# none of it.
#
# nanopb is a PUBLIC dependency: the bodies are schema/admin.proto's generated structs, and the
# outcome's status is control.proto's StatusCode.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/envelope.cpp" "src/keys.cpp" "src/challenges.cpp"
        INCLUDE_DIRS "include"
        REQUIRES crypto nanopb
    )
    return()
endif()

obduck_host_library(obduck_e2e_envelope src/envelope.cpp src/keys.cpp src/challenges.cpp)
target_link_libraries(obduck_e2e_envelope PUBLIC obduck_crypto obduck_nanopb)

# The header, the checks before the envelope opens in their order, the seal and the open, and
# the challenge table's bounds, driven directly. Classes 10 and 11 are run by hub_admin's and
# gauge_management's vector runners.
obduck_add_host_test(e2e_envelope_test
    SOURCES test/e2e_envelope_test.cpp
    LIBRARIES obduck_e2e_envelope
)

# What the class 10 and 11 runners share, in test/envelope_vector_support.hpp. Host only.
add_library(obduck_e2e_envelope_vector_support INTERFACE)
target_include_directories(obduck_e2e_envelope_vector_support INTERFACE
                           "${CMAKE_CURRENT_SOURCE_DIR}/test")
# obduck_add_host_test links the harness itself.
target_link_libraries(obduck_e2e_envelope_vector_support INTERFACE obduck_e2e_envelope
                      obduck_vectors)
