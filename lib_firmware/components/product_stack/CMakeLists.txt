# Component: product_stack - the device's complete product-protocol stack, assembled.
#
# DEVICE ONLY. Every rule lives in `provisioning`, `usb_protocol` and `usb_transport`, each
# host-tested. This component holds what is left: building those objects from the flash
# partitions and reading the chip's identity. Without it, fw_hub and fw_gauge would carry two
# copies of the same wiring, and the second copy would drift.

#
# Three files are not device-only. topic_plan.cpp and telemetry_layout.cpp turn the provisioned
# dictionary into the Hub's RT plan and its Console view's layout with the same canonical
# parser, so fw_hub never depends on gauge_ui itself. gauge_display.cpp assembles a Gauge's
# display bundles (D-094) over storage interfaces, so its boot order is host-tested and the
# object exchange corpus runs against it. All three have a host build and host tests.

if(ESP_PLATFORM)
idf_component_register(
    SRCS "src/product_stack.cpp" "src/topic_plan.cpp" "src/telemetry_layout.cpp"
         "src/gauge_display.cpp"
    INCLUDE_DIRS "include"
    REQUIRES usb_transport usb_protocol provisioning provisioning_flash rt_publisher hub_runtime
             boot_identity
    PRIV_REQUIRES gauge_ui display_bundle object_store nanopb crypto freertos heap esp_hw_support
                  esp_app_format bootloader_support esp_timer log
)
    return()
endif()

# The Hub's RT plan and its Console-view layout (telemetry_layout.cpp, D-081), both read from
# the dictionary by the one canonical parser.
obduck_host_library(obduck_product_stack_plan src/topic_plan.cpp src/telemetry_layout.cpp)
target_link_libraries(obduck_product_stack_plan PUBLIC obduck_rt_publisher obduck_hub_runtime
                      PRIVATE obduck_gauge_ui)

obduck_add_host_test(product_stack_topic_plan_test
    SOURCES test/product_stack_topic_plan_test.cpp
    LIBRARIES obduck_product_stack_plan obduck_vectors
)

# A Gauge's display bundles, assembled in display_bundle's boot order (gauge_display.hpp). The
# object exchange corpus's real-activator runner (display_bundle/test) builds its Gauge from it.
obduck_host_library(obduck_product_stack_display src/gauge_display.cpp)
target_link_libraries(obduck_product_stack_display
    PUBLIC obduck_display_bundle obduck_object_store obduck_gauge_ui)

# The boot wiring: FACTORY and FAULTED consider nothing, the built-in layout, the installed one
# after a restart, the panel's profile arriving after boot, IdentifyGauge, and the digest size
# a maximal bundle needs, through the real dispatcher over simulated flash.
obduck_add_host_test(product_stack_display_test
    SOURCES test/product_stack_display_test.cpp
    LIBRARIES obduck_product_stack_display obduck_vectors
)
target_include_directories(product_stack_display_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/../display_bundle/test"
    "${CMAKE_CURRENT_SOURCE_DIR}/../object_store/test")
