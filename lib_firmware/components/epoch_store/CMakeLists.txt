# Component: epoch_store - the persisted transmit epoch (D-045) as a wire::EpochStore over one
# durable 16-bit cell: the tri-state load, a read-back check on every store, and a refusal to
# move the epoch backwards. Host-testable; the NVS cell is device-only, in epoch_store_nvs.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/epoch_store.cpp"
        INCLUDE_DIRS "include"
        REQUIRES wire
    )
    return()
endif()

obduck_host_library(obduck_epoch_store src/epoch_store.cpp)
target_link_libraries(obduck_epoch_store PUBLIC obduck_wire)

obduck_add_host_test(epoch_store_test
    SOURCES test/epoch_store_test.cpp
    LIBRARIES obduck_epoch_store obduck_radio_session obduck_link_loopback obduck_vectors
)
