# Component: link_loopback - the in-memory Link used by host tests.
#
# Registered for ESP-IDF so it stays compilable for the target, but no application should
# put it in its REQUIRES: fw_hub and fw_gauge set `COMPONENTS main` so it is not built into
# product firmware.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/link_loopback.cpp"
        INCLUDE_DIRS "include"
        REQUIRES link
    )
    return()
endif()

obduck_host_library(obduck_link_loopback src/link_loopback.cpp)
target_link_libraries(obduck_link_loopback PUBLIC obduck_link)

obduck_add_host_test(link_loopback_test
    SOURCES test/link_loopback_test.cpp
    LIBRARIES obduck_link_loopback
)
