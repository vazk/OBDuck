# Component: object_store - the typed object transfer's flash staging slot (D-094).
#
# FlashObjectStagingStore implements usb_protocol's ObjectStagingStore over provisioning's
# StagingFlash, the same raw-NOR interface provisioning's own staging slot uses, so the Gauge's
# disp_stage partition is reached through provisioning_flash's PartitionStagingFlash and the
# host tests cut power over the same simulated flash. Pure logic over caller-owned storage:
# the whole of it builds and is tested on the host.
#
# usb_protocol and provisioning are PUBLIC: the public header implements the one's interface
# over the other's. The dependency runs this way only; neither includes anything here.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/flash_object_staging_store.cpp"
        INCLUDE_DIRS "include"
        REQUIRES usb_protocol provisioning
        PRIV_REQUIRES crypto
    )
    return()
endif()

obduck_host_library(obduck_object_store src/flash_object_staging_store.cpp)
target_link_libraries(obduck_object_store PUBLIC obduck_usb_protocol obduck_provisioning
                      PRIVATE obduck_crypto)

# Power cuts at every byte of opening, staging and clearing, and a transaction through the
# real dispatcher resumed after a cut at every point of its chunks.
obduck_add_host_test(object_staging_test
    SOURCES test/object_staging_test.cpp
    LIBRARIES obduck_object_store
)
target_include_directories(object_staging_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")

# usb_object_exchanges_v1.json on the firmware endpoint: every scenario against the real
# dispatcher, this flash staging slot and real SHA-256, with reboots over the same simulated
# flash, and a fake ObjectActivator in place of display_bundle's. Here rather than in
# usb_protocol, which never depends on this component.
obduck_add_host_test(usb_object_exchange_vector_test
    SOURCES test/usb_object_exchange_vector_test.cpp
    LIBRARIES obduck_object_store obduck_vectors
)
target_include_directories(usb_object_exchange_vector_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")

# The tests hash with crypto::sha256 directly. obduck_crypto already reaches their link line
# through provisioning and this component; naming it again would put it there twice, which
# Apple's ld warns about, so only its headers are added.
foreach(test_target object_staging_test usb_object_exchange_vector_test)
    target_include_directories(${test_target} PRIVATE
                               $<TARGET_PROPERTY:obduck_crypto,INTERFACE_INCLUDE_DIRECTORIES>)
endforeach()
