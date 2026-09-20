# Component: wire - the frozen radio wire format. NetHeader, the version gate, nonce
# construction and the sender's epoch sequence, replay windows, and frame protect/open.
#
# It depends on `link` only for LINK_MAX_PAYLOAD_BYTES, which is where the frame size cap
# belongs: the tightest link sets it. It does not know which link is underneath
# (invariant 9).

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/net_header.cpp" "src/nonce.cpp" "src/replay.cpp" "src/frame.cpp" "src/rt.cpp"
        INCLUDE_DIRS "include"
        REQUIRES crypto link
    )
    return()
endif()

obduck_host_library(obduck_wire
    src/net_header.cpp
    src/nonce.cpp
    src/replay.cpp
    src/frame.cpp
    src/rt.cpp
)
target_link_libraries(obduck_wire PUBLIC obduck_crypto obduck_link)

obduck_add_host_test(wire_header_test
    SOURCES test/wire_header_test.cpp
    LIBRARIES obduck_wire obduck_vectors
)

obduck_add_host_test(wire_nonce_test
    SOURCES test/wire_nonce_test.cpp
    LIBRARIES obduck_wire obduck_vectors
)

obduck_add_host_test(wire_replay_test
    SOURCES test/wire_replay_test.cpp
    LIBRARIES obduck_wire obduck_vectors
)

obduck_add_host_test(wire_frame_test
    SOURCES test/wire_frame_test.cpp
    LIBRARIES obduck_wire obduck_vectors
)

obduck_add_host_test(wire_rt_test
    SOURCES test/wire_rt_test.cpp
    LIBRARIES obduck_wire obduck_vectors
)
