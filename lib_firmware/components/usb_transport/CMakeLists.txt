# Component: usb_transport - the product protocol as a session over a byte stream (R3).
#
# Dual-build: the session is pure logic and is tested on the host against a memory stream and,
# end to end, against a pseudo-terminal. The FreeRTOS pump that hands a device's USB bytes to
# the session is device-only and its source is listed in the ESP-IDF branch alone. It holds no
# protocol logic, per CLAUDE.md.
#
# The TinyUSB descriptors and callbacks are NOT here: they belong to each application, because
# a Hub composes two CDC interfaces and a Gauge one, and the Gauge's USB wiring is not settled.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/product_session.cpp" "src/product_pump.cpp"
        INCLUDE_DIRS "include"
        REQUIRES usb_protocol
        PRIV_REQUIRES freertos esp_system
    )
    return()
endif()

obduck_host_library(obduck_usb_transport src/product_session.cpp)
target_link_libraries(obduck_usb_transport PUBLIC obduck_usb_protocol)

obduck_add_host_test(usb_transport_session_test
    SOURCES test/usb_transport_session_test.cpp
    LIBRARIES obduck_usb_transport
)
