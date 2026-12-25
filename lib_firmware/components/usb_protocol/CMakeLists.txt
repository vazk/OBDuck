# Component: usb_protocol - the MVP Console USB product protocol.
#
# Dual-build: ESP-IDF first, then the host build. The source list appears once so the two
# builds cannot drift.
#
# Its dependencies are the nanopb component, because the payload codec is the generated
# schema/generated/usb.pb.* behind the typed structs in messages.hpp (D-059), and
# boot_identity, whose CommandTarget checks every ExecuteCommand (D-082). The record
# framing, the dispatcher's authority rules and the telemetry backpressure slot are pure byte
# and state logic, which is what lets the whole of gate G2 be verified on a laptop as
# CLAUDE.md requires. Crypto and storage enter through the Digest and StagingStore interfaces
# in dispatcher.hpp; a driver never enters this component.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS
            "src/framing.cpp"
            "src/message_types.cpp"
            "src/messages.cpp"
            "src/dispatcher.cpp"
            "src/object_messages.cpp"
            "src/object_dispatch.cpp"
            "src/telemetry.cpp"
        INCLUDE_DIRS "include"
        REQUIRES boot_identity
        PRIV_REQUIRES nanopb
    )
    return()
endif()

obduck_host_library(obduck_usb_protocol
    src/framing.cpp
    src/message_types.cpp
    src/messages.cpp
    src/dispatcher.cpp
    src/object_messages.cpp
    src/object_dispatch.cpp
    src/telemetry.cpp
)

# PRIVATE: only messages.cpp sees nanopb; the public headers expose none of it. PUBLIC:
# dispatcher.hpp names boot_identity::CommandTarget.
target_link_libraries(obduck_usb_protocol PUBLIC obduck_boot_identity PRIVATE obduck_nanopb)

obduck_add_host_test(usb_framing_test
    SOURCES test/usb_framing_test.cpp
    LIBRARIES obduck_usb_protocol obduck_vectors
)

obduck_add_host_test(usb_messages_test
    SOURCES test/usb_messages_test.cpp
    LIBRARIES obduck_usb_protocol obduck_vectors
)

obduck_add_host_test(usb_dispatcher_test
    SOURCES test/usb_dispatcher_test.cpp
    LIBRARIES obduck_usb_protocol obduck_vectors
)

# The object transfer and IdentifyGauge (D-094) against fakes of the three object seams.
obduck_add_host_test(usb_object_dispatcher_test
    SOURCES test/usb_object_dispatcher_test.cpp
    LIBRARIES obduck_usb_protocol obduck_vectors
)

# ExecuteCommand through the dispatcher and a real CommandTarget (step 7, D-082).
obduck_add_host_test(usb_command_test
    SOURCES test/usb_command_test.cpp
    LIBRARIES obduck_usb_protocol obduck_vectors
)

# The telemetry test runs a producer and a consumer on two threads, because that is the
# arrangement the publisher documents. Threads::Threads is a no-op on macOS and -pthread on
# Linux.
find_package(Threads REQUIRED)
obduck_add_host_test(usb_telemetry_test
    SOURCES test/usb_telemetry_test.cpp
    LIBRARIES obduck_usb_protocol Threads::Threads
)

obduck_add_host_test(usb_fuzz_test
    SOURCES test/usb_fuzz_test.cpp
    LIBRARIES obduck_usb_protocol obduck_vectors
)

target_include_directories(usb_framing_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")
target_include_directories(usb_messages_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")
target_include_directories(usb_dispatcher_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")
target_include_directories(usb_command_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")
target_include_directories(usb_object_dispatcher_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")
target_include_directories(usb_fuzz_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/test")
