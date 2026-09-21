# Component: provisioning - the per-device bundle and the configuration store (R3).
#
# D-068 defines the bundle; docs/17-mvp-usb-protocol.md defines the transaction that carries
# it. Everything here is pure logic over caller-owned storage, so the whole of it builds and
# is tested on the host, as CLAUDE.md requires of protocol code.
#
# nanopb is a PUBLIC dependency, unlike in usb_protocol. The decoded bundle IS the device's
# configuration - its keys, roster and dictionary - so the generated struct is the type the
# rest of the firmware reads, not an encoding detail to hide behind a second copy.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/bundle.cpp" "src/config_store.cpp" "src/usb_activator.cpp"
        INCLUDE_DIRS "include"
        REQUIRES nanopb crypto usb_protocol
    )
    return()
endif()

obduck_host_library(obduck_provisioning src/bundle.cpp src/config_store.cpp src/usb_activator.cpp)
# usb_protocol is PUBLIC because UsbBundleActivator implements its interface in a public
# header. The dependency runs this way only: usb_protocol never includes anything here.
target_link_libraries(obduck_provisioning PUBLIC obduck_nanopb obduck_usb_protocol PRIVATE obduck_crypto)

# The test links gauge_ui for its canonical dictionary parser, to prove the injected check
# is wired to the real thing. The component itself does not depend on gauge_ui.
obduck_add_host_test(provisioning_bundle_test
    SOURCES test/provisioning_bundle_test.cpp
    LIBRARIES obduck_provisioning obduck_gauge_ui obduck_vectors
)

obduck_add_host_test(provisioning_config_store_test
    SOURCES test/provisioning_config_store_test.cpp
    LIBRARIES obduck_provisioning
)

# End to end: USB records through the real dispatcher into the real activator, validator and
# store, then a reboot. Links gauge_ui read-only, for the parser the Gauge actually runs.
obduck_add_host_test(provisioning_usb_activator_test
    SOURCES test/provisioning_usb_activator_test.cpp
    LIBRARIES obduck_provisioning obduck_gauge_ui obduck_vectors
)
