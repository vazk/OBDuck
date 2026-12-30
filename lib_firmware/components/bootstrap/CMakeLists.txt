# Component: bootstrap - device C's side of the V1 provisioning bootstrap (D-096,
# docs/14-wire-format.md § "V1 provisioning bootstrap - frozen"): the frame and its
# fragmentation, the transcript-bound key schedule, sealed records, the lockstep session over
# srp6a's server wrapper, and the requester's refusals for host tests that play the Console.
#
# It knows the link's address type and nothing below it, so its runner drives it frame by frame
# with vector class 12's scenarios. It needs srp6a, which the host builds only with the mbedtls
# crypto backend.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/frame.cpp" "src/record.cpp" "src/device.cpp" "src/requester.cpp"
        INCLUDE_DIRS "include"
        REQUIRES crypto link srp6a
    )
    return()
endif()

if(NOT TARGET obduck_srp_server)
    message(WARNING "bootstrap is not built: it needs srp6a, which only OBDUCK_CRYPTO_BACKEND=mbedtls builds.")
    return()
endif()

obduck_host_library(obduck_bootstrap src/frame.cpp src/record.cpp src/device.cpp src/requester.cpp)
target_link_libraries(obduck_bootstrap PUBLIC obduck_crypto obduck_link obduck_srp_server)

obduck_add_host_test(bootstrap_vector_test
    SOURCES test/bootstrap_vector_test.cpp
    LIBRARIES obduck_bootstrap obduck_vectors
)
