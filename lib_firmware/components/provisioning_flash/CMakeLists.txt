# Component: provisioning_flash - device-only flash glue for the provisioning stores.
#
# Holds no policy: the power-safety, the staging format and every rule about a configuration
# are in `provisioning`, where they are host-tested against flash that loses power on command.
# This maps those stores' two storage interfaces onto esp_partition, and nothing else.
#
# Not in the host build (lib_firmware/CMakeLists.txt), for the same reason as can_twai: there
# is nothing here that a host test could usefully exercise except esp_partition itself.

if(ESP_PLATFORM)
idf_component_register(
    SRCS "src/partition_storage.cpp"
    INCLUDE_DIRS "include"
    REQUIRES provisioning esp_partition
)
    return()
endif()
