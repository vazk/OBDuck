# Component: bridge_rx - the receive-only Bridge's view of the Hub's RT broadcast: the Console's
# TelemetryEvent (MVP-PLAN.md step 4b, D-069), over rt_receiver's binding and freshness, which
# the Gauge shares.
#
# It has no send path. Its tests drive the Hub's real publisher (rt_publisher, which
# obduck_product_stack_plan brings with the Hub's plan from the committed dictionary) into it
# over link_loopback, loss and a held group included.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/bridge_rx.cpp"
        INCLUDE_DIRS "include"
        REQUIRES rt_receiver usb_protocol
    )
    return()
endif()

obduck_host_library(obduck_bridge_rx src/bridge_rx.cpp)
target_link_libraries(obduck_bridge_rx PUBLIC obduck_rt_receiver obduck_usb_protocol)

obduck_add_host_test(bridge_rx_test
    SOURCES test/bridge_rx_test.cpp
    LIBRARIES obduck_bridge_rx obduck_product_stack_plan obduck_link_loopback obduck_vectors
)
