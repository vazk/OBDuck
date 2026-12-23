# Component: slcan - LAWICEL SLCAN over can::Bus (D-038, MVP-PLAN.md step 1).
#
# It depends on `can` and on nothing USB: the device build hands it bytes from the SLCAN CDC
# interface, and the host tests hand it strings.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/slcan.cpp"
        INCLUDE_DIRS "include"
        REQUIRES can
    )
    return()
endif()

obduck_host_library(obduck_slcan src/slcan.cpp)
target_link_libraries(obduck_slcan PUBLIC obduck_can)

obduck_add_host_test(slcan_test
    SOURCES test/slcan_test.cpp
    LIBRARIES obduck_slcan obduck_can_fake
)
