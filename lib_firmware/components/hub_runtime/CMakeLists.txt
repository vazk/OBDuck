# Component: hub_runtime - the Hub's runtime as a directly attached Console sees it: its own RT
# as TelemetryEvent (gate G2, D-081), and the domain state behind ExecuteCommand (step 7,
# D-082). And the Hub's radio in the parts that are not ESP-NOW (step 5): its roster as pairwise
# peers, and its answer to a Gauge's ctl GetStatus (radio_peers.hpp).
#
# Written against rt_publisher's observer and usb_protocol's messages only, so its tests drive
# the Hub's real publisher over link_loopback. It takes the dictionary as a TelemetryLayout,
# which product_stack reads with the canonical parser, so fw_hub never depends on gauge_ui.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/telemetry_view.cpp" "src/commands.cpp" "src/radio_peers.cpp"
        INCLUDE_DIRS "include"
        REQUIRES rt_publisher usb_protocol wire provisioning radio_runner ctl_dispatch crypto
    )
    return()
endif()

obduck_host_library(obduck_hub_runtime src/telemetry_view.cpp src/commands.cpp src/radio_peers.cpp)
target_link_libraries(obduck_hub_runtime PUBLIC obduck_rt_publisher obduck_usb_protocol obduck_wire
                      obduck_provisioning obduck_radio_runner obduck_ctl_dispatch)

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

# Wire-format class 9, command_authority_v1.json: every step through the Hub's real USB
# dispatcher and HubCommands, and its radio steps through ctl_dispatch, sharing one
# CommandTarget (docs/17 § Step 7 — commands).
obduck_add_host_test(command_authority_vector_test
    SOURCES test/command_authority_vector_test.cpp
    LIBRARIES obduck_product_stack_plan obduck_hub_runtime obduck_ctl_dispatch
              obduck_link_loopback obduck_vectors
)

# Every command payload fuzzed through the same three doors: no state mutation, no record and
# no allocation from malformed or unauthorized input (docs/17 § Step 7 — commands).
obduck_add_host_test(hub_command_fuzz_test
    SOURCES test/hub_command_fuzz_test.cpp
    LIBRARIES obduck_product_stack_plan obduck_hub_runtime obduck_ctl_dispatch
              obduck_link_loopback obduck_vectors
)
