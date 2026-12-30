# The complete list of shared components that ship in a product image. A component added to
# lib_firmware/components that a product will use belongs in this list the same day, or the
# target compiler never sees it until the product grows a dependency on it.
#
# Deliberately absent: link_loopback and vectors, which are host-test support and must never
# reach a product image (lib_firmware/README.md), and the protocol bench's bench_core, which is
# test equipment under tools/protocol_bench/ and is not on this application's search path.
idf_component_register(
    SRCS "compile_check_main.cpp"
    INCLUDE_DIRS "."
    REQUIRES
        link
        crypto
        wire
        pair_keys
        srp6a
        bootstrap
        join_proof
        beacon
        boot_identity
        usb_protocol
        nanopb
        gauge_ui
        provisioning
        provisioning_flash
        display_bundle
        object_store
        usb_transport
        product_stack
        can
        slcan
        can_twai
        radio_session
        ctl_transport
        ctl_dispatch
        radio_runner
        epoch_store
        epoch_store_nvs
        link_espnow
        rt_publisher
        hub_runtime
        rt_receiver
        bridge_rx
        gauge_link
        e2e_envelope
        hub_admin
        gauge_management
)
