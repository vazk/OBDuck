# Component: can_twai - can::Controller on the ESP32-S3 TWAI peripheral.
#
# DEVICE ONLY, deliberately. It is the hardware half of the seam `can::Bus` is written
# against and holds no policy, so there is nothing here a host test could check that the
# `can` tests do not. lib_firmware/CMakeLists.txt does not list it, and the host build would
# do nothing with it if it did.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/can_twai.cpp"
        INCLUDE_DIRS "include"
        REQUIRES can esp_driver_twai
        PRIV_REQUIRES esp_driver_gpio esp_timer
    )
    return()
endif()
