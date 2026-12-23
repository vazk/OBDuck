# Component: ctl_transport - the ctl fragment transport of docs/14-wire-format.md (D-074,
# D-077 to D-079): the fragment codec, and the streams, window, ACK and NACK, retransmission,
# deadlines, close codes and transmit budget above radio_session's one protected ctl frame.
#
# It knows nothing about which link is underneath (invariant 9). Its fragment test is the
# firmware runner for vector class 13.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/fragment.cpp"
        INCLUDE_DIRS "include"
        REQUIRES wire
    )
    return()
endif()

obduck_host_library(obduck_ctl_transport src/fragment.cpp)
target_link_libraries(obduck_ctl_transport PUBLIC obduck_wire)

obduck_add_host_test(ctl_fragment_vector_test
    SOURCES test/fragment_vector_test.cpp
    LIBRARIES obduck_ctl_transport obduck_vectors
)
