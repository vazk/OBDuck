# Component: ctl_dispatch - the meaning of a ctl request (docs/14-wire-format.md section
# "Message registry"; D-048, D-075, D-077 rules 11 to 14, D-079 rule 6): the CtlEnvelope, the
# critical rule, routing by msg_type, Echo and its rate, and on the Hub GetStatus through
# boot_identity's CommandTarget with every radio mutation refused. Plus the asking side's
# request builders and answer readers.
#
# It implements ctl_transport's Responder and knows nothing below it, so its tests drive it
# directly and over two sessions on link_loopback.
#
# nanopb is a PUBLIC dependency, as in provisioning: the StatusReport a StatusProvider fills
# and the answers the client returns are the generated structs, not a second copy of them.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/envelope.cpp" "src/dispatcher.cpp" "src/client.cpp"
        INCLUDE_DIRS "include"
        REQUIRES ctl_transport nanopb boot_identity
    )
    return()
endif()

obduck_host_library(obduck_ctl_dispatch src/envelope.cpp src/dispatcher.cpp src/client.cpp)
target_link_libraries(obduck_ctl_dispatch PUBLIC obduck_ctl_transport obduck_nanopb
                      obduck_boot_identity)

# Every branch, driven through on_request() with the clock in the test's hand. Links vectors
# to pin the status and detail codes to usb_authority_v1.json.
obduck_add_host_test(ctl_dispatch_test
    SOURCES test/ctl_dispatch_test.cpp
    LIBRARIES obduck_ctl_dispatch obduck_vectors
)

# The dispatcher as the Hub's responder and the Gauge's, over two radio sessions and two
# transports on link_loopback, keyed from the committed vectors' public test keys.
obduck_add_host_test(ctl_dispatch_loopback_test
    SOURCES test/ctl_dispatch_loopback_test.cpp
    LIBRARIES obduck_ctl_dispatch obduck_link_loopback obduck_vectors
)
