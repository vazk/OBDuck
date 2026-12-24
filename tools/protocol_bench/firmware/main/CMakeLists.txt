# The bench's glue: radio, NVS, tasks and the USB console. Its logic is bench_core, which is
# host-tested; what is here is what needs a board.
idf_component_register(
    SRCS "bench_main.cpp"
    INCLUDE_DIRS "."
    REQUIRES
        bench_core
        radio_session
        radio_runner
        ctl_transport
        ctl_dispatch
        boot_identity
        link_espnow
        epoch_store
        epoch_store_nvs
        wire
        beacon
        crypto
        link
        nvs_flash
        esp_wifi
        esp_timer
        esp_driver_usb_serial_jtag
        esp_app_format
        app_update
        bootloader_support
        heap
        esp_system
        esp_hw_support
)
