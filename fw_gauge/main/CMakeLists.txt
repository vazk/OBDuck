# Gauge application component.
#
# `main` REQUIRES gauge_ui, which is what makes the shared component actually compile for
# esp32s3: fw_gauge sets `COMPONENTS main crypto`, so ESP-IDF builds main's dependency
# closure and nothing else. gauge_ui pulls in `wire` and `crypto` behind it, so this is also
# the first product application that compiles `wire` for the target.
#
# EMBED_FILES puts the canonical dictionary in the image as BYTES, to be parsed at boot. Not
# EMBED_TXTFILES: that appends a NUL the canonical text does not contain, the length then
# counts it, and the parser rightly refuses a dictionary that does not end in a newline.
# It is deliberately not #included as generated C structs: a Gauge that resolved layouts
# through compile-time structs could only ever render the signals that existed when it was
# built, which is what invariant 8 forbids. Only the file's content is read here; nothing
# under schema/ is generated or modified by this build.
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
        "gauge_usb.cpp"
        "display/panel.cpp"
        "display/touch_ft3168.cpp"
        "display/gauge_lvgl.cpp"
    INCLUDE_DIRS "."
    REQUIRES
        link
        gauge_ui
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
        esp_driver_usb_serial_jtag
    EMBED_FILES "${CMAKE_CURRENT_LIST_DIR}/../../schema/generated/sigdict_canonical_v1.txt"
)
