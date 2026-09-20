# Component: beacon - the D-046 beacon plane bodies, receive rules and cadence.
#
# It depends on `link` only for the 6-byte Address type, because the candidate Hub MAC comes
# from link receive metadata and never from a beacon body. It does NOT depend on `wire`: a
# beacon body is independent of the framing that carries it, and keeping the dependency out
# means the body encoder cannot quietly start reading header fields.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/beacon.cpp"
        INCLUDE_DIRS "include"
        REQUIRES link
    )
    return()
endif()

obduck_host_library(obduck_beacon src/beacon.cpp)
target_link_libraries(obduck_beacon PUBLIC obduck_link)

# The test links `wire` as well, because class 8 covers the protected packets and not only
# the bodies.
obduck_add_host_test(beacon_test
    SOURCES test/beacon_test.cpp
    LIBRARIES obduck_beacon obduck_wire obduck_vectors
)
