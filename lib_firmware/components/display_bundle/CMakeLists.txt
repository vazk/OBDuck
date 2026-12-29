# Component: display_bundle - display bundle format 2, its validator, the two display slots and
# the object family's activator and status for display bundles (D-094, step 7b).
#
# docs/14-wire-format.md § "Display bundle format 2 - candidate" defines the bytes and the rule
# order; docs/17-mvp-usb-protocol.md § "Object transfer and layout install" the commit and the
# boot selection. Pure logic over caller-owned storage, so all of it builds and is tested on the
# host against simulated flash.
#
# nanopb is PUBLIC: the decoded struct is part of DecodedBundle, which callers allocate.
# gauge_ui is PUBLIC: the bundle decodes into its DisplayLayout and is checked against its
# parsed SignalDictionary. usb_protocol is PUBLIC for the object_service.hpp interfaces this
# implements, and provisioning for SlotStorage, the slot interface its flash adapter serves.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/bundle.cpp" "src/slot_store.cpp" "src/display_store.cpp"
        INCLUDE_DIRS "include"
        REQUIRES nanopb crypto gauge_ui usb_protocol provisioning
    )
    # gauge_render's bitmap value-font option draws four faces, so the image reports four
    # (bundle.hpp's SUPPORTED_VALUE_FONTS, D-102).
    if(CONFIG_OBDUCK_GAUGE_VALUE_FONTS_BITMAP)
        target_compile_definitions(${COMPONENT_LIB} PUBLIC OBDUCK_GAUGE_VALUE_FONTS_BITMAP=1)
    endif()
    return()
endif()

obduck_host_library(obduck_display_bundle src/bundle.cpp src/slot_store.cpp src/display_store.cpp)
target_link_libraries(obduck_display_bundle
    PUBLIC obduck_nanopb obduck_gauge_ui obduck_usb_protocol obduck_provisioning
    PRIVATE obduck_crypto)

# Vector class 17, display_bundle_v2.json: every case's decode, install and boot verdicts and a
# refused commit's status and detail, through the real activator and store over simulated flash.
obduck_add_host_test(display_bundle_vector_test
    SOURCES test/display_bundle_vector_test.cpp
    LIBRARIES obduck_display_bundle obduck_vectors
)
target_include_directories(display_bundle_vector_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")

# Boot selection, fallback, commit to the slot not in use, and power cuts at every byte.
obduck_add_host_test(display_bundle_store_test
    SOURCES test/display_bundle_store_test.cpp
    LIBRARIES obduck_display_bundle obduck_vectors
)
target_include_directories(display_bundle_store_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")

# P1 § 5.6 items 1 and 4: the decoder and validator, and the boot selection over mutated slots,
# bounded and with zero allocations.
obduck_add_host_test(display_bundle_fuzz_test
    SOURCES test/display_bundle_fuzz_test.cpp
    LIBRARIES obduck_display_bundle obduck_vectors
)
target_include_directories(display_bundle_fuzz_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")

# usb_object_exchanges_v1.json through the REAL activator: every scenario against a Gauge built
# as product_stack builds one (product_stack's GaugeDisplay, whose host library is defined
# later in lib_firmware/CMakeLists.txt; CMake resolves the name at generate time), with the
# display slots and object staging on simulated flash. object_store's runner pins the dispatcher
# with a fake activator; this one pins the Gauge. It borrows object_store's simulated NOR flash.
obduck_add_host_test(display_bundle_exchange_vector_test
    SOURCES test/display_bundle_exchange_vector_test.cpp
    LIBRARIES obduck_product_stack_display obduck_vectors
)
target_include_directories(display_bundle_exchange_vector_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/test"
    "${CMAKE_CURRENT_SOURCE_DIR}/../object_store/test")
