# Component: epoch_store_nvs - DEVICE ONLY. The persisted transmit epoch's cell in NVS.
#
# All the logic - the tri-state load, the read-back check, the forward-only rule - is in
# `epoch_store`, which is host-tested. This is the three NVS calls under it, so it has no
# host build and is not listed in lib_firmware/CMakeLists.txt.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/nvs_epoch_cell.cpp"
        INCLUDE_DIRS "include"
        REQUIRES epoch_store nvs_flash
    )
    return()
endif()
