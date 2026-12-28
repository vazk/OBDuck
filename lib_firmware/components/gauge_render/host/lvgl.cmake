# LVGL 9.6.0 for the host build of gauge_render (GV7).
#
# The Gauge takes LVGL from the ESP-IDF component manager (lvgl/lvgl 9.6.0~1, versions.json
# lvgl_lvgl). The host build takes the same release, found in this order:
#
#   1. OBDUCK_LVGL_DIR, when it is set;
#   2. fw_gauge's managed component, once `make firmware-build` has fetched it;
#   3. build/vendor/lvgl-9.6.0, extracted from the GitHub release tarball of tag v9.6.0, which
#      is downloaded once into build/vendor/ and checked against the SHA-256 versions.json
#      records (lvgl_lvgl.host_source).
#
# Whichever it is must say 9.6.0 in lv_version.h. With none of them and no network, the
# renderer's host targets are skipped, loudly, and the rest of the host build is unchanged.
#
# LVGL is third-party code built to its own standard: compiled with warnings off, its headers
# included as SYSTEM so they cannot fail this repository's -Werror.

set(OBDUCK_LVGL_VERSION "9.6.0")
set(OBDUCK_LVGL_URL "https://github.com/lvgl/lvgl/archive/refs/tags/v9.6.0.tar.gz")
set(OBDUCK_LVGL_SHA256 "b20ee3acc1bba13c62d854f9ebd62e4c51e0b443b1e0225892e86442defa84df")

set(OBDUCK_LVGL_DIR "" CACHE PATH "An LVGL ${OBDUCK_LVGL_VERSION} source tree for the host renderer")

get_filename_component(OBDUCK_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)

function(obduck_lvgl_version_of dir out_var)
    set(version "")
    if(EXISTS "${dir}/include/lvgl/lv_version.h")
        file(STRINGS "${dir}/include/lvgl/lv_version.h" lines REGEX "#define LVGL_VERSION_(MAJOR|MINOR|PATCH) ")
        set(parts "")
        foreach(key MAJOR MINOR PATCH)
            foreach(line ${lines})
                if(line MATCHES "LVGL_VERSION_${key} ([0-9]+)")
                    list(APPEND parts "${CMAKE_MATCH_1}")
                endif()
            endforeach()
        endforeach()
        string(REPLACE ";" "." version "${parts}")
    endif()
    set(${out_var} "${version}" PARENT_SCOPE)
endfunction()

set(_lvgl_dir "")
if(OBDUCK_LVGL_DIR)
    set(_lvgl_dir "${OBDUCK_LVGL_DIR}")
elseif(EXISTS "${OBDUCK_REPO_ROOT}/fw_gauge/managed_components/lvgl__lvgl/lvgl.h")
    set(_lvgl_dir "${OBDUCK_REPO_ROOT}/fw_gauge/managed_components/lvgl__lvgl")
else()
    set(_vendor "${OBDUCK_REPO_ROOT}/build/vendor")
    set(_tree "${_vendor}/lvgl-${OBDUCK_LVGL_VERSION}")
    set(_tarball "${_vendor}/lvgl-${OBDUCK_LVGL_VERSION}.tar.gz")
    if(NOT EXISTS "${_tree}/lvgl.h")
        if(NOT EXISTS "${_tarball}")
            message(STATUS "gauge_render: downloading LVGL ${OBDUCK_LVGL_VERSION} (about 110 MB, once)")
            file(DOWNLOAD "${OBDUCK_LVGL_URL}" "${_tarball}.part" STATUS _status TLS_VERIFY ON)
            list(GET _status 0 _code)
            if(_code EQUAL 0)
                file(RENAME "${_tarball}.part" "${_tarball}")
            else()
                file(REMOVE "${_tarball}.part")
            endif()
        endif()
        if(EXISTS "${_tarball}")
            file(SHA256 "${_tarball}" _hash)
            if(NOT _hash STREQUAL OBDUCK_LVGL_SHA256)
                message(FATAL_ERROR "gauge_render: ${_tarball} has SHA-256 ${_hash}, not the pinned ${OBDUCK_LVGL_SHA256}. Delete it.")
            endif()
            file(ARCHIVE_EXTRACT INPUT "${_tarball}" DESTINATION "${_vendor}")
        endif()
    endif()
    if(EXISTS "${_tree}/lvgl.h")
        set(_lvgl_dir "${_tree}")
    endif()
endif()

if(_lvgl_dir STREQUAL "")
    message(WARNING "SKIPPED: no LVGL ${OBDUCK_LVGL_VERSION} tree and no network to fetch one, so gauge_render's host "
                    "library, its tests and the golden render harness are not built. Set OBDUCK_LVGL_DIR or run "
                    "'make firmware-build' once.")
    return()
endif()

obduck_lvgl_version_of("${_lvgl_dir}" _found_version)
if(NOT _found_version STREQUAL OBDUCK_LVGL_VERSION)
    message(FATAL_ERROR "gauge_render: ${_lvgl_dir} is LVGL '${_found_version}', not the pinned ${OBDUCK_LVGL_VERSION}")
endif()
message(STATUS "gauge_render: LVGL ${_found_version} from ${_lvgl_dir}")

file(GLOB_RECURSE _lvgl_sources CONFIGURE_DEPENDS "${_lvgl_dir}/src/*.c")
add_library(obduck_lvgl STATIC ${_lvgl_sources})
target_include_directories(obduck_lvgl SYSTEM PUBLIC
    "${_lvgl_dir}"
    "${_lvgl_dir}/include"
    "${CMAKE_CURRENT_LIST_DIR}"
)
target_compile_definitions(obduck_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)
# Optimised even in a Debug build: it is the pixels, and the harness renders over a hundred faces.
target_compile_options(obduck_lvgl PRIVATE -w -O2)
set_target_properties(obduck_lvgl PROPERTIES C_STANDARD 99)
