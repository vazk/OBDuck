# Bridge application component.
#
# bridge_rx decides what counts and what is fresh; radio_session authenticates and decodes;
# link_espnow's receive-only link carries frames in and cannot carry any out. gauge_ui parses
# the provisioned dictionary and keeps per-group freshness, as it does on a Gauge.
# product_stack brings the provisioning stores and the product-protocol task; bridge_usb.cpp
# gives it the S3's built-in USB-Serial-JTAG port (D-070).
#
# No send-side component is required: not rt_publisher, not epoch_store. The Bridge has no
# epoch because it protects nothing.

idf_component_register(
    SRCS "bridge_main.cpp" "bridge_usb.cpp"
    INCLUDE_DIRS "."
    REQUIRES
        bridge_rx
        radio_session
        link
        link_espnow
        gauge_ui
        wire
        product_stack
        provisioning
        usb_protocol
        usb_transport
        nanopb
        esp_timer
        nvs_flash
        esp_wifi
        esp_driver_usb_serial_jtag
)
