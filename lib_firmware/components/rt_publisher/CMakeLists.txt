# Component: rt_publisher - the Hub's RT publication from a simulated source, with the two
# beacons (MVP-PLAN.md step 4b, D-069).
#
# Written against radio_session only, so its tests run over link_loopback. It takes the
# dictionary as a TopicPlan rather than depending on gauge_ui: fw_hub must not depend on a
# display component beyond the parser provisioning already injects.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/rt_publisher.cpp"
        INCLUDE_DIRS "include"
        REQUIRES radio_session beacon wire
    )
    return()
endif()

obduck_host_library(obduck_rt_publisher src/rt_publisher.cpp)
target_link_libraries(obduck_rt_publisher PUBLIC obduck_radio_session obduck_beacon obduck_wire)

obduck_add_host_test(rt_publisher_test
    SOURCES test/rt_publisher_test.cpp
    LIBRARIES obduck_rt_publisher obduck_link_loopback
)
