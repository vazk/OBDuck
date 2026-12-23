# Component: link - the link-layer interface every transport is written against.
#
# Dual-build: ESP-IDF first, then the host build. The source list appears once so the two
# builds cannot drift.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/link.cpp" "src/lane_queues.cpp"
        INCLUDE_DIRS "include"
    )
    return()
endif()

obduck_host_library(obduck_link src/link.cpp src/lane_queues.cpp)

obduck_add_host_test(link_test
    SOURCES test/link_test.cpp
    LIBRARIES obduck_link
)

obduck_add_host_test(lane_queues_test
    SOURCES test/lane_queues_test.cpp
    LIBRARIES obduck_link
)
