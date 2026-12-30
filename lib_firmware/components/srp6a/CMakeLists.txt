# Component: srp6a - ESP-IDF's SRP6a (esp_srp), the V1 PAKE (D-096), compiled from the copy
# vendored byte for byte in lib_firmware/third_party/esp_srp.
#
# One implementation on both builds (D-057): the device compiles the same two files ESP-IDF's
# protocomm component would, without protocomm itself, whose CMakeLists pulls in Bluetooth, an
# HTTP server, the console and UART. The host compiles them against the vendored mbedTLS.
#
# esp_srp.c logs the setup code ("Username: %s | Passphrase: %s"), the private exponent b, x
# and S at debug level. Both builds compile those calls out: the device by forcing
# LOG_LOCAL_LEVEL to INFO for this component, the host because its esp_log.h stand-in expands
# ESP_LOGD to nothing. tools/ci/check_secret_logging.py checks each build's object file for
# the string, so a debug build of this component cannot pass by accident.
#
# Beside the vendored code, src/srp_server.cpp is OBDuck's server wrapper for class 12 (D-096):
# its own salt and verifier, the A range check, one esp_srp handle per attempt, and wiping.
# include/obduck/srp6a/srp_server.hpp says what it adds and why.

set(OBDUCK_ESP_SRP_DIR "${CMAKE_CURRENT_LIST_DIR}/../../third_party/esp_srp")

if(ESP_PLATFORM)
    idf_component_register(
        SRCS "${OBDUCK_ESP_SRP_DIR}/src/esp_srp.c" "${OBDUCK_ESP_SRP_DIR}/src/esp_srp_mpi.c"
             "src/srp_server.cpp"
        INCLUDE_DIRS "${OBDUCK_ESP_SRP_DIR}/include" "include"
        PRIV_INCLUDE_DIRS "${OBDUCK_ESP_SRP_DIR}/src"
        PRIV_REQUIRES mbedtls esp_hw_support log crypto
    )
    target_compile_definitions(${COMPONENT_LIB} PRIVATE "LOG_LOCAL_LEVEL=ESP_LOG_INFO")
    return()
endif()

# --------------------------------------------------------------------------------------
# Host build only, from here down.
# --------------------------------------------------------------------------------------

if(NOT TARGET obduck_mbedtls)
    message(WARNING "srp6a is not built: it needs the vendored mbedTLS, which only OBDUCK_CRYPTO_BACKEND=mbedtls builds.")
    return()
endif()

# The host build root declares CXX only, and these are C.
enable_language(C)

add_library(obduck_srp6a STATIC
    "${OBDUCK_ESP_SRP_DIR}/src/esp_srp.c"
    "${OBDUCK_ESP_SRP_DIR}/src/esp_srp_mpi.c"
    "host/src/host_random.c"
)
target_compile_features(obduck_srp6a PRIVATE c_std_99)

# host/include holds the one ESP-IDF header esp_srp.h itself includes (esp_err.h) and the
# test's random-source hook. host/private holds the headers only esp_srp's own sources
# include: esp_log.h, esp_random.h, and empty stand-ins for mbedtls/entropy.h and
# mbedtls/ctr_drbg.h, which esp_srp_mpi.h includes and never uses. They are -I directories,
# so they are found before the vendored mbedTLS's -isystem ones.
target_include_directories(obduck_srp6a PUBLIC "${OBDUCK_ESP_SRP_DIR}/include" "host/include")
target_include_directories(obduck_srp6a PRIVATE "${OBDUCK_ESP_SRP_DIR}/src" "host/private")
target_link_libraries(obduck_srp6a PRIVATE obduck_mbedtls)

obduck_add_host_test(srp6a_test
    SOURCES test/srp6a_test.cpp
    LIBRARIES obduck_srp6a obduck_vectors
)

# OBDuck's wrapper, held to the repository's warnings, which the vendored C above is not.
obduck_host_library(obduck_srp_server src/srp_server.cpp)
target_link_libraries(obduck_srp_server PUBLIC obduck_srp6a PRIVATE obduck_crypto obduck_mbedtls)

obduck_add_host_test(srp_server_test
    SOURCES test/srp_server_test.cpp
    LIBRARIES obduck_srp_server obduck_vectors
)
