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
        SRCS "src/bundle.cpp" "src/config_store.cpp" "src/usb_activator.cpp" "src/staging_store.cpp" "src/device_state.cpp" "src/buffered_digest.cpp"
        INCLUDE_DIRS "include"
        REQUIRES nanopb crypto usb_protocol
    )
    return()
endif()

obduck_host_library(obduck_provisioning src/bundle.cpp src/config_store.cpp src/usb_activator.cpp src/staging_store.cpp src/device_state.cpp src/buffered_digest.cpp)
# usb_protocol is PUBLIC because UsbBundleActivator implements its interface in a public
# header. The dependency runs this way only: usb_protocol never includes anything here.
target_link_libraries(obduck_provisioning PUBLIC obduck_nanopb obduck_usb_protocol PRIVATE obduck_crypto)

# The test links gauge_ui for its canonical dictionary parser, to prove the injected check
# is wired to the real thing. The component itself does not depend on gauge_ui.
obduck_add_host_test(provisioning_bundle_test
    SOURCES test/provisioning_bundle_test.cpp
    LIBRARIES obduck_provisioning obduck_gauge_ui obduck_vectors
)

obduck_add_host_test(provisioning_device_state_test
    SOURCES test/provisioning_device_state_test.cpp
    LIBRARIES obduck_provisioning obduck_gauge_ui obduck_vectors
)
target_include_directories(provisioning_device_state_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")

obduck_add_host_test(provisioning_config_store_test
    SOURCES test/provisioning_config_store_test.cpp
    LIBRARIES obduck_provisioning
)

# Power cuts at every byte of the staging store and of a whole transaction on top of it.
# Links gauge_ui for the same reason the activator test does.
obduck_add_host_test(provisioning_staging_test
    SOURCES test/provisioning_staging_test.cpp
    LIBRARIES obduck_provisioning obduck_gauge_ui obduck_vectors
)
target_include_directories(provisioning_staging_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")

# A complete device behind a pseudo-terminal: the firmware's real provisioning stack with a
# simulated flash and a pty for USB, so the real command-line tool can be driven against it
# with no board attached (app_console/src/provisioning/provision_e2e.test.ts). A tool, not a
# test: it is built and left for the Console's end-to-end test to run. As a provisioned
# Bridge it also hears a simulated Hub over link_loopback, for `provision_cli watch`
# (step 4b); those targets are defined later in lib_firmware/CMakeLists.txt.
add_executable(provision_device_sim test/provision_device_sim.cpp)
target_include_directories(provision_device_sim PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")
# obduck_provisioning is not named here, though the sim uses it: it arrives PUBLIC through
# product_stack_plan -> hub_runtime. CMake keeps every named library in the order given and
# appends what they need after them, so naming it as well puts it on the line a second time,
# after hub_runtime, and Apple's ld warns about the duplicate. No reordering avoids that.
target_link_libraries(provision_device_sim PRIVATE obduck_usb_transport obduck_vectors
                      obduck_bridge_rx obduck_product_stack_plan obduck_link_loopback)
target_compile_features(provision_device_sim PRIVATE cxx_std_17)
target_compile_options(provision_device_sim PRIVATE ${OBDUCK_HOST_WARNINGS})

# End to end: USB records through the real dispatcher into the real activator, validator and
# store, then a reboot. Links gauge_ui read-only, for the parser the Gauge actually runs.
obduck_add_host_test(provisioning_usb_activator_test
    SOURCES test/provisioning_usb_activator_test.cpp
    LIBRARIES obduck_provisioning obduck_gauge_ui obduck_vectors
)

# G2 items 4 to 6, usb_exchanges_v1.json: every firmware scenario against a Hub built as
# product_stack builds one - the dispatcher, flash staging, SHA-256, activator and store - with
# reboots over the same simulated flash. Here rather than in usb_protocol, which never depends
# on this component; gauge_ui supplies the canonical parser, as on the device.
obduck_add_host_test(usb_exchange_vector_test
    SOURCES test/usb_exchange_vector_test.cpp
    LIBRARIES obduck_provisioning obduck_gauge_ui obduck_vectors
)
target_include_directories(usb_exchange_vector_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")
