# Component: pair_keys - D-044 pair-root derivation for one peer edge.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/pair_keys.cpp"
        INCLUDE_DIRS "include"
        REQUIRES crypto
    )
    return()
endif()

obduck_host_library(obduck_pair_keys src/pair_keys.cpp)
target_link_libraries(obduck_pair_keys PUBLIC obduck_crypto)

obduck_add_host_test(pair_keys_test
    SOURCES test/pair_keys_test.cpp
    LIBRARIES obduck_pair_keys obduck_vectors
)
