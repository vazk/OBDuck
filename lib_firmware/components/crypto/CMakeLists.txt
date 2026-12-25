# Component: crypto - SHA-256, HMAC-SHA256, HKDF and ChaCha20-Poly1305 behind one thin
# interface.
#
# D-057 selects mbedTLS, so `mbedtls` is the default on both builds and `portable` stays
# selectable as the cross-check: two independent implementations passing the same
# known-answer vectors say more than either one alone.
#
# Selecting the source list here, above the ESP_PLATFORM split, keeps one list for both
# builds - so the host tests and the firmware build cannot end up on different backends by
# accident.
#
# Adding a backend is: one .cpp implementing include/obduck/crypto/crypto.hpp, one branch
# below, and a run of crypto_test, which is written against the interface and therefore
# proves whichever backend is linked.
#
#   cmake -S lib_firmware -B build/host -DOBDUCK_CRYPTO_BACKEND=portable

set(OBDUCK_CRYPTO_BACKEND "mbedtls" CACHE STRING
    "Crypto backend for obduck::crypto: mbedtls or portable")
set_property(CACHE OBDUCK_CRYPTO_BACKEND PROPERTY STRINGS mbedtls portable)

if(OBDUCK_CRYPTO_BACKEND STREQUAL "mbedtls")
    set(OBDUCK_CRYPTO_SOURCES "src/crypto_mbedtls.cpp")
    # ESP-IDF ships mbedTLS, so the device gains no new dependency. Private, because
    # include/obduck/crypto/crypto.hpp exposes no mbedTLS type.
    set(OBDUCK_CRYPTO_IDF_REQUIRES mbedtls)
elseif(OBDUCK_CRYPTO_BACKEND STREQUAL "portable")
    set(OBDUCK_CRYPTO_SOURCES "src/crypto_portable.cpp")
    set(OBDUCK_CRYPTO_IDF_REQUIRES "")
else()
    message(FATAL_ERROR
        "OBDUCK_CRYPTO_BACKEND='${OBDUCK_CRYPTO_BACKEND}' is not a backend this component "
        "implements. See lib_firmware/components/crypto/README.md.")
endif()

if(ESP_PLATFORM)
    idf_component_register(
        SRCS ${OBDUCK_CRYPTO_SOURCES}
        INCLUDE_DIRS "include"
        PRIV_REQUIRES ${OBDUCK_CRYPTO_IDF_REQUIRES}
    )
    return()
endif()

# --------------------------------------------------------------------------------------
# Host build only, from here down.
# --------------------------------------------------------------------------------------

if(OBDUCK_CRYPTO_BACKEND STREQUAL "mbedtls")
    # The host's copy of mbedTLS: upstream 3.6.6 sources, vendored, built here rather than
    # installed. ../../third_party/mbedtls/README.md says what is in it and why it is not a
    # package manager's job. Only the files the four primitives reach are compiled; a file
    # left out of this list is a compile or link error, never a silently different build.
    set(OBDUCK_MBEDTLS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/mbedtls")

    # The host build root declares CXX only, and these are C.
    enable_language(C)

    # bignum, bignum_core and sha512 are ESP-IDF's SRP6a's (D-096), which the srp6a component
    # compiles; they are listed here so the host has one mbedTLS archive under one config.
    add_library(obduck_mbedtls STATIC
        "${OBDUCK_MBEDTLS_DIR}/library/bignum.c"
        "${OBDUCK_MBEDTLS_DIR}/library/bignum_core.c"
        "${OBDUCK_MBEDTLS_DIR}/library/chacha20.c"
        "${OBDUCK_MBEDTLS_DIR}/library/chachapoly.c"
        "${OBDUCK_MBEDTLS_DIR}/library/constant_time.c"
        "${OBDUCK_MBEDTLS_DIR}/library/hkdf.c"
        "${OBDUCK_MBEDTLS_DIR}/library/md.c"
        "${OBDUCK_MBEDTLS_DIR}/library/platform_util.c"
        "${OBDUCK_MBEDTLS_DIR}/library/poly1305.c"
        "${OBDUCK_MBEDTLS_DIR}/library/sha256.c"
        "${OBDUCK_MBEDTLS_DIR}/library/sha512.c"
    )
    target_compile_features(obduck_mbedtls PRIVATE c_std_99)

    # SYSTEM, so third-party headers cannot fail this repository's -Werror. OBDuck code is
    # held to those warnings; vendored code is held to its own upstream standard.
    target_include_directories(obduck_mbedtls SYSTEM PUBLIC "${OBDUCK_MBEDTLS_DIR}/include")
    target_include_directories(obduck_mbedtls PRIVATE "${OBDUCK_MBEDTLS_DIR}/library")

    # src/obduck_mbedtls_config.h replaces upstream's default configuration outright, and
    # everything that includes an mbedTLS header must see the same one - the vendored
    # sources and src/crypto_mbedtls.cpp alike. Hence PUBLIC.
    target_include_directories(obduck_mbedtls SYSTEM PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(obduck_mbedtls PUBLIC
        "MBEDTLS_CONFIG_FILE=\"obduck_mbedtls_config.h\"")
endif()

obduck_host_library(obduck_crypto ${OBDUCK_CRYPTO_SOURCES})

if(OBDUCK_CRYPTO_BACKEND STREQUAL "mbedtls")
    # PRIVATE: obduck_crypto's own sources need the headers and the config; its consumers
    # need only the archive at link time.
    target_link_libraries(obduck_crypto PRIVATE obduck_mbedtls)
endif()

obduck_add_host_test(crypto_test
    SOURCES test/crypto_test.cpp
    LIBRARIES obduck_crypto obduck_vectors
)
