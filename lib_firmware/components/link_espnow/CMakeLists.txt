# Component: link_espnow - DEVICE ONLY. `link::Link` over ESP-IDF's own `esp_now` API (D-073).
#
# Two links: EspNowLink, which sends and receives, and EspNowReceiveLink, which only receives
# and contains no call to esp_now_send (the receive-only Bridge, D-069). Each is its own
# translation unit, so an image that uses only the second does not link a send.
#
# It holds no protocol logic: it moves opaque bytes and reports what the radio said, so
# there is nothing here a host test could prove that link_loopback and radio_session do not
# already. It has no host build and is not listed in lib_firmware/CMakeLists.txt; the ESP-IDF
# compile check in tools/ci/idf_compile_check builds it for esp32s3.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/link_espnow.cpp" "src/espnow_receive_link.cpp"
        INCLUDE_DIRS "include"
        REQUIRES link esp_wifi
        PRIV_REQUIRES esp_netif esp_event esp_timer
    )
    return()
endif()
