# Gauge application component.
#
# `main` REQUIRES gauge_ui, which is what makes the shared component actually compile for
# esp32s3: fw_gauge sets `COMPONENTS main crypto`, so ESP-IDF builds main's dependency
# closure and nothing else. gauge_ui pulls in `wire` and `crypto` behind it, so this is also
# the first product application that compiles `wire` for the target.
#
# EMBED_TXTFILES puts the canonical dictionary in the image as BYTES, to be parsed at boot.
# It is deliberately not #included as generated C structs: a Gauge that resolved layouts
# through compile-time structs could only ever render the signals that existed when it was
# built, which is what invariant 8 forbids. Only the file's content is read here; nothing
# under schema/ is generated or modified by this build.

# ---------------------------------------------------------------------------------------
# THE DISPLAY STACK IS NOT BUILT BY DEFAULT.
#
# display/ holds the SH8601 panel bring-up, the FT3168 touch, and the LVGL 9 gauge
# rendering. It needs three components from the ESP Component Registry, and every dependency
# version in this repository is pinned in versions.json - which this work package does not
# own. Writing the versions into a manifest here would create a second source of truth for
# them, so the manifest is not written; the exact pins are reported instead.
#
# TO TURN IT ON (all four steps, in order):
#
#   1. Record these pins in versions.json (latest releases as read from the registry on
#      2026-09-20; none of them is installed or compiled here):
#          lvgl/lvgl                        9.6.0
#          espressif/esp_lcd_sh8601         2.0.1
#          espressif/esp_lcd_touch_ft5x06   1.1.1
#      docs/07-libraries.md names `waveshare/esp_lcd_sh8601` (latest 2.0.0) rather than the
#      espressif one. Both expose esp_lcd_new_panel_sh8601 and the same config macros, so
#      the code below builds against either - but the two documents should be made to agree,
#      and docs/ is not this work package's to edit.
#   2. Create main/idf_component.yml from the block in ../README.md.
#   3. Fill in main/display/board_pins.hpp from the board SCHEMATIC and define
#      OBDUCK_GAUGE_PINS_VERIFIED. The published pinout table is wrong - see
#      docs/10-display-ui.md.
#   4. Uncomment the three marked lines below.
# ---------------------------------------------------------------------------------------

set(OBDUCK_GAUGE_DISPLAY_SRCS
    "display/panel_sh8601.cpp"
    "display/touch_ft3168.cpp"
    "display/gauge_lvgl.cpp"
)

set(OBDUCK_GAUGE_DISPLAY_REQUIRES
    esp_lcd
    esp_driver_spi
    esp_driver_i2c
    esp_driver_gpio
    esp_timer
    esp_lcd_sh8601
    esp_lcd_touch_ft5x06
    lvgl
)

idf_component_register(
    SRCS
        "gauge_main.cpp"
        # ${OBDUCK_GAUGE_DISPLAY_SRCS}       # <-- step 4: uncomment for the display stack
    INCLUDE_DIRS "."
    REQUIRES
        link
        gauge_ui
        esp_timer
        # ${OBDUCK_GAUGE_DISPLAY_REQUIRES}   # <-- step 4: uncomment for the display stack
    EMBED_TXTFILES "${CMAKE_CURRENT_LIST_DIR}/../../schema/generated/sigdict_canonical_v1.txt"
)

# target_compile_definitions(${COMPONENT_LIB} PRIVATE OBDUCK_GAUGE_DISPLAY=1)  # <-- step 4
