# Gauge application component.
#
# `main` REQUIRES gauge_ui, which is what makes the shared component actually compile for
# esp32s3: fw_gauge sets `COMPONENTS main crypto`, so ESP-IDF builds main's dependency
# closure and nothing else.
#
# The radio (gauge_radio.cpp, MVP-PLAN.md step 5): rt_receiver decides what counts on the air
# and when a group is stale, gauge_link reads the configuration and joins the Hub, radio_runner
# owns the radio, and link_espnow is the only layer that knows ESP-NOW exists. The dictionary is
# the provisioned one: no dictionary is embedded in the image, so there is nothing to fall back
# to (invariant 1).
#
# product_stack brings the provisioning stores and the product-protocol task; gauge_usb.cpp gives
# it the S3's built-in USB-Serial-JTAG port (D-070). Both work on the unsigned path: nothing in them touches
# display/ or a display GPIO.
#
# display/ is always compiled, so `make ci` proves it still builds. Whether it RUNS is decided
# at boot by the owner's sign-off in display/board_pins.hpp. esp_lcd_sh8601, esp_lcd_touch_ft5x06
# and lvgl come from main/idf_component.yml, which versions.json pins.

idf_component_register(
    SRCS
        "gauge_main.cpp"
        "gauge_radio.cpp"
        "gauge_usb.cpp"
        "display/panel.cpp"
        "display/touch_ft3168.cpp"
        "display/gauge_lvgl.cpp"
    INCLUDE_DIRS "."
    REQUIRES
        link
        gauge_ui
        gauge_render
        gauge_link
        rt_receiver
        radio_session
        radio_runner
        ctl_transport
        ctl_dispatch
        link_espnow
        epoch_store
        epoch_store_nvs
        wire
        product_stack
        usb_protocol
        usb_transport
        nanopb
        esp_timer
        esp_lcd
        esp_driver_spi
        esp_driver_i2c
        esp_driver_gpio
        heap
        nvs_flash
        esp_wifi
        esp_driver_usb_serial_jtag
)
