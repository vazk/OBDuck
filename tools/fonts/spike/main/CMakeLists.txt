# The spike's one component. The fonts are generated, not committed: 62 LVGL C fonts are 2.6 MB
# of source. Write them first, from the repository root:
#
#   python3 tools/fonts/measure_fonts.py --spike-assets build/font_spike_assets
#
# FONT_SPIKE_ASSETS in the environment points somewhere else.
get_filename_component(repo_root "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
if(DEFINED ENV{FONT_SPIKE_ASSETS})
    set(assets "$ENV{FONT_SPIKE_ASSETS}")
else()
    set(assets "${repo_root}/build/font_spike_assets")
endif()
if(NOT EXISTS "${assets}/spike_fonts.c")
    message(FATAL_ERROR "The font spike's fonts are missing from ${assets}. Run "
                        "`python3 tools/fonts/measure_fonts.py --spike-assets build/font_spike_assets` "
                        "from the repository root first.")
endif()
file(GLOB font_sources "${assets}/*.c")

idf_component_register(
    SRCS
        "font_spike_main.cpp"
        "${repo_root}/fw_gauge/main/display/panel.cpp"
        ${font_sources}
    INCLUDE_DIRS "." "${repo_root}/fw_gauge/main" "${assets}"
    EMBED_FILES "${assets}/spike_value_face.ttf"
    REQUIRES
        esp_timer
        esp_lcd
        esp_driver_spi
        esp_driver_gpio
        heap
        esp_system
        freertos
)

# Every allocation LVGL makes passes through lv_malloc_core or lv_realloc_core. Wrapping them
# counts the allocations a run of frames makes, and where they landed, without touching LVGL.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=lv_malloc_core" "-Wl,--wrap=lv_realloc_core")
