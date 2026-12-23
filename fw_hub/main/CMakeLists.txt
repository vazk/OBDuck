# hub_radio.cpp is step 4b's glue (D-069): rt_publisher over radio_session over link_espnow,
# with the epoch in NVS. Nothing here names gauge_ui: the plan comes from product_stack, which
# already holds the dictionary parser provisioning injects (D-068).
idf_component_register(
    SRCS "hub_main.cpp" "hub_usb.cpp" "hub_radio.cpp"
    INCLUDE_DIRS "."
    REQUIRES link can slcan can_twai product_stack usb_protocol usb_transport nanopb
             rt_publisher radio_session link_espnow epoch_store epoch_store_nvs wire beacon
    PRIV_REQUIRES esp_driver_gpio esp_hw_support esp_timer nvs_flash esp_wifi
)
