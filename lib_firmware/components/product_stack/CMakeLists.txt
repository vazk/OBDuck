# Component: product_stack - the device's complete product-protocol stack, assembled.
#
# DEVICE ONLY. Every rule lives in `provisioning`, `usb_protocol` and `usb_transport`, each
# host-tested. This component holds what is left: building those objects from the flash
# partitions and reading the chip's identity. Without it, fw_hub and fw_gauge would carry two
# copies of the same wiring, and the second copy would drift.

if(ESP_PLATFORM)
idf_component_register(
    SRCS "src/product_stack.cpp"
    INCLUDE_DIRS "include"
    REQUIRES usb_transport usb_protocol provisioning provisioning_flash
    PRIV_REQUIRES gauge_ui nanopb crypto freertos heap esp_hw_support esp_app_format bootloader_support log
)
    return()
endif()
