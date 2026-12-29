# Component: gauge_render - the Gauge's renderer: a RenderPlan drawn with LVGL 9 in the compiled
# styles (D-100, GV7).
#
# It reads the generated style tables (schema/generated/gauge_styles_generated.hpp, GV5) and the
# generated bitmap fonts (fonts/, tools/fonts/gen_gauge_fonts.py), and it decides nothing about the
# data: that is gauge_ui's. It builds for the Gauge and for the host, where its tests and the
# golden render harness run it against LVGL 9.6.0 (host/lvgl.cmake).
#
# CMAKE_CURRENT_LIST_DIR, not CMAKE_CURRENT_SOURCE_DIR: see components/nanopb/CMakeLists.txt.

set(OBDUCK_GAUGE_RENDER_SOURCES
    "src/scene.cpp"
    "src/prims.cpp"
    "src/painter.cpp"
    "src/canvas.cpp"
    "src/renderer.cpp"
    "fonts/gauge_fonts_generated.cpp"
)
file(GLOB OBDUCK_GAUGE_FONT_SOURCES "${CMAKE_CURRENT_LIST_DIR}/fonts/*.c")
set(OBDUCK_GAUGE_STYLES_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../schema/generated")

if(NOT EXISTS "${OBDUCK_GAUGE_STYLES_DIR}/gauge_styles_generated.hpp")
    message(FATAL_ERROR "schema/generated/gauge_styles_generated.hpp is missing. It is generated and "
                        "committed: run 'python3 tools/gen_gauge_styles.py'.")
endif()

if(ESP_PLATFORM)
    idf_component_register(
        SRCS ${OBDUCK_GAUGE_RENDER_SOURCES} ${OBDUCK_GAUGE_FONT_SOURCES}
        INCLUDE_DIRS "include"
        PRIV_INCLUDE_DIRS "src" "${OBDUCK_GAUGE_STYLES_DIR}"
        REQUIRES gauge_ui lvgl__lvgl
    )
    # The generated fonts are lv_font_conv's code, held to its own standard.
    set_source_files_properties(${OBDUCK_GAUGE_FONT_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")
    return()
endif()

enable_language(C)
include("${CMAKE_CURRENT_LIST_DIR}/host/lvgl.cmake")
if(NOT TARGET obduck_lvgl)
    return()
endif()

add_library(obduck_gauge_fonts STATIC ${OBDUCK_GAUGE_FONT_SOURCES})
target_link_libraries(obduck_gauge_fonts PUBLIC obduck_lvgl)
target_compile_options(obduck_gauge_fonts PRIVATE -w)

obduck_host_library(obduck_gauge_render ${OBDUCK_GAUGE_RENDER_SOURCES})
target_include_directories(obduck_gauge_render PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(obduck_gauge_render SYSTEM PRIVATE "${OBDUCK_GAUGE_STYLES_DIR}")
target_link_libraries(obduck_gauge_render PUBLIC obduck_gauge_ui obduck_lvgl obduck_gauge_fonts)

# A display for the host: LVGL into a 466 x 466 RGB565 framebuffer, through the same two partial
# buffers the Gauge uses.
add_library(obduck_gauge_render_host_display STATIC test/host_display.cpp)
target_include_directories(obduck_gauge_render_host_display PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/test")
target_compile_options(obduck_gauge_render_host_display PRIVATE ${OBDUCK_HOST_WARNINGS})
target_link_libraries(obduck_gauge_render_host_display PUBLIC obduck_lvgl)

obduck_add_host_test(gauge_render_test
    SOURCES test/gauge_render_test.cpp
    LIBRARIES obduck_gauge_render obduck_gauge_render_host_display
)
target_include_directories(gauge_render_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(gauge_render_test SYSTEM PRIVATE "${OBDUCK_GAUGE_STYLES_DIR}")

# What the renderer asks the panel to send, for the common cases and a scripted run (GV7).
obduck_add_host_test(gauge_render_budget
    SOURCES test/gauge_render_budget_test.cpp
    LIBRARIES obduck_gauge_render obduck_gauge_render_host_display
)
target_include_directories(gauge_render_budget SYSTEM PRIVATE "${OBDUCK_GAUGE_STYLES_DIR}")

# The golden render harness: every case of a style's renders/index.json, drawn here and compared
# with its golden PNG by docs/18's acceptance rules (test/golden_harness.cpp says how). The cases
# are built from index.json and the generator's own sample channels and histories by
# tools/gauge_render_cases.py, at configure time; without Python 3 the harness is skipped.
find_package(Python3 COMPONENTS Interpreter QUIET)
get_filename_component(OBDUCK_REPO_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_executable(gauge_render_golden test/golden_harness.cpp)
target_link_libraries(gauge_render_golden PRIVATE obduck_gauge_render obduck_gauge_render_host_display)
target_include_directories(gauge_render_golden PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(gauge_render_golden SYSTEM PRIVATE "${OBDUCK_GAUGE_STYLES_DIR}")
# Optimised in a Debug build too: it compares eight colour masks of over a hundred faces.
target_compile_options(gauge_render_golden PRIVATE ${OBDUCK_HOST_WARNINGS} -O2)
target_compile_features(gauge_render_golden PRIVATE cxx_std_17)

# One golden ctest, `name`, for `style`: its cases written now, its failures allowed by `expect`
# (in test/, one PNG name and its reason a line), its diff maps in golden_<style>/. Further
# arguments go to the harness.
function(obduck_add_golden_test name style expect)
    set(renders "${OBDUCK_REPO_DIR}/schema/gauge_styles/${style}/renders")
    set(cases "${CMAKE_CURRENT_BINARY_DIR}/${style}_cases.txt")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${OBDUCK_REPO_DIR}/tools/gauge_render_cases.py" ${style} "${cases}"
        RESULT_VARIABLE status
    )
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${OBDUCK_REPO_DIR}/tools/gauge_render_cases.py"
        "${OBDUCK_REPO_DIR}/tools/gauge_gen/gen.py"
        "${renders}/index.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/test/${expect}")
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "tools/gauge_render_cases.py failed for ${style}")
    endif()
    add_test(NAME ${name}
        COMMAND gauge_render_golden --cases "${cases}" --renders "${renders}"
                --expect "${CMAKE_CURRENT_SOURCE_DIR}/test/${expect}"
                --out "${CMAKE_CURRENT_BINARY_DIR}/golden_${style}" ${ARGN})
endfunction()

# A GV9 style, one line each: gauge_render_golden_<style>, allowed the failures in
# test/golden_expected_failures_<style>.txt.
function(obduck_add_style_golden_test style)
    obduck_add_golden_test(gauge_render_golden_${style} ${style} golden_expected_failures_${style}.txt)
endfunction()

if(Python3_Interpreter_FOUND)
    # rounded_ring, with the system screens.
    obduck_add_golden_test(gauge_render_golden rounded_ring golden_expected_failures.txt
        --system "${OBDUCK_REPO_DIR}/schema/gauge_styles/_system")
    obduck_add_style_golden_test(needle_dial)
    obduck_add_style_golden_test(glow_arc)
    obduck_add_style_golden_test(flat_block)
    obduck_add_style_golden_test(led_segments)
    obduck_add_style_golden_test(tick_scale)
    obduck_add_style_golden_test(fine_line)
else()
    message(WARNING "SKIPPED: no Python 3, so the golden render harness has no cases and does not run")
endif()
