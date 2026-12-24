# Host-build helpers shared by every lib_firmware component.
#
# These functions exist only in the host build. A component CMakeLists.txt returns early
# under ESP-IDF (see lib_firmware/README.md), so they are never called there.

set(OBDUCK_HOST_WARNINGS -Wall -Wextra -Wpedantic -Werror)

# OBDUCK_HOST_SANITIZE=ON builds every host target, C and C++, with AddressSanitizer and
# UndefinedBehaviorSanitizer. `make host-sanitize` sets it (tools/ci/host_sanitize.sh).
# -fno-sanitize-recover=undefined makes the first UB report abort the test program, so a
# finding fails CTest instead of scrolling past in its output. This file is included before
# any add_subdirectory(), so the directory-scoped options below reach every component.
option(OBDUCK_HOST_SANITIZE "Build the host tests with ASan and UBSan" OFF)

if(OBDUCK_HOST_SANITIZE)
    set(OBDUCK_SANITIZE_FLAGS -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    add_compile_options(${OBDUCK_SANITIZE_FLAGS})
    add_link_options(${OBDUCK_SANITIZE_FLAGS})
endif()

# obduck_host_library(<target> <source> [<source> ...])
#
# Declares a component's host static library. `include/` is exported, `src/` is not, which
# is what keeps a component's private headers private.
function(obduck_host_library target_name)
    if(NOT ARGN)
        message(FATAL_ERROR "obduck_host_library(${target_name}) needs at least one source file")
    endif()

    add_library(${target_name} STATIC ${ARGN})
    target_include_directories(${target_name} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_compile_features(${target_name} PUBLIC cxx_std_17)
    target_compile_options(${target_name} PRIVATE ${OBDUCK_HOST_WARNINGS})
endfunction()

# obduck_add_host_test(<name> SOURCES <source>... [LIBRARIES <target>...])
#
# Builds one CTest executable. The name is the CTest test name, so keep it descriptive.
function(obduck_add_host_test test_name)
    cmake_parse_arguments(OBDUCK_TEST "" "" "SOURCES;LIBRARIES" ${ARGN})

    if(NOT OBDUCK_TEST_SOURCES)
        message(FATAL_ERROR "obduck_add_host_test(${test_name}) needs SOURCES")
    endif()

    add_executable(${test_name} ${OBDUCK_TEST_SOURCES})
    target_link_libraries(${test_name} PRIVATE obduck_test_main ${OBDUCK_TEST_LIBRARIES})
    target_compile_features(${test_name} PRIVATE cxx_std_17)
    target_compile_options(${test_name} PRIVATE ${OBDUCK_HOST_WARNINGS})

    add_test(NAME ${test_name} COMMAND ${test_name})
endfunction()
