# Component: link - the link-layer interface every transport is written against.
#
# Dual-build: ESP-IDF first, then the host build. The source list appears once so the two
# builds cannot drift.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/link.cpp"
        INCLUDE_DIRS "include"
    )
    return()
endif()

obduck_host_library(obduck_link src/link.cpp)

obduck_add_host_test(link_test
    SOURCES test/link_test.cpp
    LIBRARIES obduck_link
)
