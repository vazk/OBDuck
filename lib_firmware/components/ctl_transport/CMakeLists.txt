# Component: ctl_transport - the ctl fragment transport of docs/14-wire-format.md (D-074,
# D-077): the fragment codec, streams, the window, ACK and NACK, retransmission, deadlines,
# close codes and the transmit budget, above radio_session's one protected ctl frame.
#
# It knows `radio_session` and nothing about which link is underneath (invariant 9), so its
# tests run two sessions over link_loopback, faults included. Its fragment test is the
# firmware runner for vector class 13.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/fragment.cpp" "src/ctl_transport.cpp"
        INCLUDE_DIRS "include"
        REQUIRES wire radio_session
    )
    return()
endif()

obduck_host_library(obduck_ctl_transport src/fragment.cpp src/ctl_transport.cpp)
target_link_libraries(obduck_ctl_transport PUBLIC obduck_wire obduck_radio_session)

obduck_add_host_test(ctl_fragment_vector_test
    SOURCES test/fragment_vector_test.cpp
    LIBRARIES obduck_ctl_transport obduck_vectors
)

obduck_add_host_test(ctl_transport_test
    SOURCES test/ctl_transport_test.cpp
    LIBRARIES obduck_ctl_transport obduck_link_loopback obduck_vectors
)
