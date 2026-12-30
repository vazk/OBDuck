# Component: gauge_management - a Gauge's end of vector class 11 (D-097, D-098): the two
# management keys from device_management_root, ManagementChallenge bound to the Gauge's
# boot_nonce, and InstallManagerPeer with its checks, over a small model of the Gauge's
# configuration. Built on e2e_envelope. Only a Gauge links it; the Bridge relays the envelope
# and links none of this.
#
# Not wired into fw_gauge yet: writing the slot, activating it and joining are Phase C's.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/gauge_management.cpp"
        INCLUDE_DIRS "include"
        REQUIRES e2e_envelope crypto nanopb
    )
    return()
endif()

obduck_host_library(obduck_gauge_management src/gauge_management.cpp)
target_link_libraries(obduck_gauge_management PUBLIC obduck_e2e_envelope obduck_crypto
                      obduck_nanopb)

# Wire-format class 11, management_envelope_v1.json: the KDF, every byte-exact envelope, and
# every scenario step through GaugeManagement, with its answers opened and compared field by
# field and the Gauge's state checked after each step.
obduck_add_host_test(management_envelope_vector_test
    SOURCES test/management_envelope_vector_test.cpp
    LIBRARIES obduck_gauge_management obduck_e2e_envelope_vector_support
)
