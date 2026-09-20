# Component: boot_identity - D-045 command-target boot nonce and the duplicate-result cache.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/boot_identity.cpp"
        INCLUDE_DIRS "include"
        REQUIRES crypto
    )
    return()
endif()

obduck_host_library(obduck_boot_identity src/boot_identity.cpp)
target_link_libraries(obduck_boot_identity PUBLIC obduck_crypto)

obduck_add_host_test(boot_identity_test
    SOURCES test/boot_identity_test.cpp
    LIBRARIES obduck_boot_identity obduck_wire obduck_vectors
)
