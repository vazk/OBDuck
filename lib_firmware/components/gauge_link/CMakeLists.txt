# Component: gauge_link - the Gauge's side of the radio (MVP-PLAN.md step 5): its radio
# configuration from its bundle, and the join that makes a beacon's candidate Hub a verified
# pairwise peer: install_peer(), then a pairwise GetStatus that must name the provisioned Hub.
#
# Written against radio_session, ctl_transport and radio_runner's NativePeers only, so its test
# runs a Hub and a Gauge on link_loopback, each on its own radio runner.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/gauge_link.cpp"
        INCLUDE_DIRS "include"
        REQUIRES radio_runner radio_session ctl_transport ctl_dispatch beacon boot_identity gauge_ui
                 provisioning pair_keys crypto link
    )
    return()
endif()

obduck_host_library(obduck_gauge_link src/gauge_link.cpp)
target_link_libraries(obduck_gauge_link PUBLIC obduck_radio_runner obduck_ctl_dispatch
                      obduck_gauge_ui obduck_provisioning)

# The Gauge's receive path end to end, over link_loopback: the Hub's real publisher, roster and
# ctl GetStatus (hub_runtime) on one radio runner, the Gauge's rt_receiver, join and interpreter
# on another. Beacon, binding, peer install, RT, a held group blank whole (D-084), and the Hub
# going silent.
obduck_add_host_test(gauge_link_test
    SOURCES test/gauge_link_test.cpp
    LIBRARIES obduck_gauge_link obduck_rt_receiver obduck_product_stack_plan obduck_link_loopback
              obduck_vectors
)

# The Hub's half of the same radio: its roster loaded from its bundle into the session's and the
# link's peer tables at each Gauge's logical address (D-084), two Gauges joining one Hub, and the
# Hub's ctl GetStatus reporting its real state. In this component because it shares the rig.
obduck_add_host_test(hub_roster_test
    SOURCES test/hub_roster_test.cpp
    LIBRARIES obduck_gauge_link obduck_rt_receiver obduck_product_stack_plan obduck_link_loopback
              obduck_vectors
)
