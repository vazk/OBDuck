# Component: radio_session - the frozen radio rules of docs/14-wire-format.md assembled into
# one send path and one receive path over `link::Link`: key selection by plane and source,
# authentication, replay, and RT/beacon decode, with every refusal counted by reason.
#
# Host-testable by construction: it knows `Link` and nothing about which link is underneath
# (invariant 9), so its tests run over link_loopback, faults included.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/radio_session.cpp"
        INCLUDE_DIRS "include"
        REQUIRES link wire beacon pair_keys crypto
    )
    return()
endif()

obduck_host_library(obduck_radio_session src/radio_session.cpp)
target_link_libraries(obduck_radio_session PUBLIC obduck_wire obduck_beacon obduck_pair_keys
    obduck_crypto obduck_link)

obduck_add_host_test(radio_session_test
    SOURCES test/radio_session_test.cpp
    LIBRARIES obduck_radio_session obduck_link_loopback obduck_vectors
)
