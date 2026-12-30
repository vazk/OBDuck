# Component: radio_runner - the one task that owns the radio, in one order: received frames,
# then RT, then ctl (rollout/execution/01-ctl-transport.md section 1.4); and the peer install
# that keeps the session's table and the link's native one together.
#
# It knows radio_session and ctl_transport and nothing about ESP-NOW (invariant 9): the frame
# source, the publisher and the native peer table are interfaces, so its tests run on the host.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/radio_runner.cpp"
        INCLUDE_DIRS "include"
        REQUIRES radio_session ctl_transport link crypto
    )
    return()
endif()

obduck_host_library(obduck_radio_runner src/radio_runner.cpp)
target_link_libraries(obduck_radio_runner PUBLIC obduck_radio_session obduck_ctl_transport
    obduck_link obduck_crypto)

obduck_add_host_test(radio_runner_test
    SOURCES test/radio_runner_test.cpp
    LIBRARIES obduck_radio_runner obduck_vectors
)

obduck_add_host_test(radio_runner_nine_peers_test
    SOURCES test/nine_peers_test.cpp
    LIBRARIES obduck_radio_runner obduck_link_loopback obduck_vectors
)
