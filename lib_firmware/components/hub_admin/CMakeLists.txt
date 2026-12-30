# Component: hub_admin - the Hub's end of vector class 10 (D-097, D-098): the four envelope keys
# from project_admin_key, AdminChallenge, the roster's pending record with its checks, and
# runtime commands through boot_identity's result cache and the state-revision precondition.
# Built on e2e_envelope. Only the Hub links it: the Bridge holds no project_admin_key and links
# no encoder for a roster or runtime envelope (D-107).
#
# Not wired into fw_hub yet. Its RuntimeDomain is the seam the Hub's runtime fills.

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "src/hub_admin.cpp"
        INCLUDE_DIRS "include"
        REQUIRES e2e_envelope boot_identity crypto nanopb
    )
    return()
endif()

obduck_host_library(obduck_hub_admin src/hub_admin.cpp)
target_link_libraries(obduck_hub_admin PUBLIC obduck_e2e_envelope obduck_boot_identity
                      obduck_crypto obduck_nanopb)

# Wire-format class 10, admin_envelope_v1.json: the KDF, every byte-exact envelope, and every
# roster and runtime scenario step through HubAdmin, with its answers opened and compared field
# by field and the Hub's state checked after each step.
obduck_add_host_test(admin_envelope_vector_test
    SOURCES test/admin_envelope_vector_test.cpp
    LIBRARIES obduck_hub_admin obduck_e2e_envelope_vector_support
)
