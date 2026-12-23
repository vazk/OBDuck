# Component: can - the classic CAN frame, the CAN mode ladder (docs/15-can-modes.md) and the
# Bus that keeps the mode, the channel and the controller consistent.
#
# No ESP-IDF dependency. The TWAI implementation of `Controller` is the separate,
# device-only component `can_twai`.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/frame.cpp" "src/mode.cpp" "src/bus.cpp"
        INCLUDE_DIRS "include"
    )
    return()
endif()

obduck_host_library(obduck_can src/frame.cpp src/mode.cpp src/bus.cpp)

# The recording fake `Controller`, shared with the tests of components built on `Bus`.
add_library(obduck_can_fake INTERFACE)
target_include_directories(obduck_can_fake INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/test_support")
target_link_libraries(obduck_can_fake INTERFACE obduck_can)

obduck_add_host_test(can_mode_test
    SOURCES test/can_mode_test.cpp
    LIBRARIES obduck_can
)

obduck_add_host_test(can_bus_test
    SOURCES test/can_bus_test.cpp
    LIBRARIES obduck_can_fake
)
