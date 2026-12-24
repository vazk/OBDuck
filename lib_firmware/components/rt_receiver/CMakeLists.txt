# Component: rt_receiver - a receiver's view of the Hub's RT broadcast: binding the provisioned
# dictionary to the Hub's ProjectBeacon, the latest values, and per-group freshness by D-084's
# rule. Shared by the receive-only Bridge (bridge_rx) and the Gauge (gauge_link), so both
# decide by one rule.
#
# A radio_session::Receiver with no send path. Its freshness is gauge_ui's SignalSnapshot, the
# rules the Gauge's interpreter renders by. The tests that drive the Hub's real publisher into
# it are bridge_rx_test and gauge_link_test, over link_loopback.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/rt_receiver.cpp"
        INCLUDE_DIRS "include"
        REQUIRES radio_session gauge_ui beacon link
    )
    return()
endif()

obduck_host_library(obduck_rt_receiver src/rt_receiver.cpp)
target_link_libraries(obduck_rt_receiver PUBLIC obduck_radio_session obduck_gauge_ui)
