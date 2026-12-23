# Component: product_stack - the device's complete product-protocol stack, assembled.
#
# DEVICE ONLY. Every rule lives in `provisioning`, `usb_protocol` and `usb_transport`, each
# host-tested. This component holds what is left: building those objects from the flash
# partitions and reading the chip's identity. Without it, fw_hub and fw_gauge would carry two
# copies of the same wiring, and the second copy would drift.

#
# One file is not device-only: topic_plan.cpp turns the provisioned dictionary into the Hub's
# RT plan with the same canonical parser, so fw_hub never depends on gauge_ui itself. It has a
# host build and a host test below.

if(ESP_PLATFORM)
idf_component_register(
    SRCS "src/product_stack.cpp" "src/topic_plan.cpp"
    INCLUDE_DIRS "include"
    REQUIRES usb_transport usb_protocol provisioning provisioning_flash rt_publisher
    PRIV_REQUIRES gauge_ui nanopb crypto freertos heap esp_hw_support esp_app_format bootloader_support log
)
    return()
endif()

obduck_host_library(obduck_product_stack_plan src/topic_plan.cpp)
target_link_libraries(obduck_product_stack_plan PUBLIC obduck_rt_publisher PRIVATE obduck_gauge_ui)

obduck_add_host_test(product_stack_topic_plan_test
    SOURCES test/product_stack_topic_plan_test.cpp
    LIBRARIES obduck_product_stack_plan obduck_vectors
)
