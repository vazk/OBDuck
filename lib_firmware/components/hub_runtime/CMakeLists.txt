# Component: hub_runtime - the Hub's runtime as a directly attached Console sees it: its own RT
# as TelemetryEvent (gate G2, D-081), and the domain state behind ExecuteCommand (step 7,
# D-082).
#
# Written against rt_publisher's observer and usb_protocol's messages only, so its tests drive
# the Hub's real publisher over link_loopback. It takes the dictionary as a TelemetryLayout,
# which product_stack reads with the canonical parser, so fw_hub never depends on gauge_ui.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/telemetry_view.cpp" "src/commands.cpp"
        INCLUDE_DIRS "include"
        REQUIRES rt_publisher usb_protocol wire
    )
    return()
endif()

obduck_host_library(obduck_hub_runtime src/telemetry_view.cpp src/commands.cpp)
target_link_libraries(obduck_hub_runtime PUBLIC obduck_rt_publisher obduck_usb_protocol obduck_wire)

# The view against the Hub's real publisher and plan, read from the committed dictionary by
# product_stack's host half.
obduck_add_host_test(hub_telemetry_test
    SOURCES test/hub_telemetry_test.cpp
    LIBRARIES obduck_product_stack_plan obduck_hub_runtime obduck_link_loopback obduck_vectors
)

# ExecuteCommand end to end: the real dispatcher and CommandTarget into HubCommands, which
# drives the real publisher on link_loopback.
obduck_add_host_test(hub_commands_test
    SOURCES test/hub_commands_test.cpp
    LIBRARIES obduck_product_stack_plan obduck_hub_runtime obduck_link_loopback obduck_vectors
)
