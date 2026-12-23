idf_component_register(
    SRCS "hub_main.cpp" "hub_usb.cpp"
    INCLUDE_DIRS "."
    REQUIRES link can slcan can_twai product_stack usb_protocol usb_transport nanopb
    PRIV_REQUIRES esp_driver_gpio esp_hw_support esp_timer
)
