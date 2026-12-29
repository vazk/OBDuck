# Component: gauge_ui - the Gauge's runtime dictionary, layout interpreter, freshness
# evaluation, burn-in policy and simulated signal source.
#
# Everything here decides WHAT to draw and none of it draws anything. There is no esp_lcd,
# no LVGL and no panel in this component, which is what lets MVP-PLAN.md step 3's three exit
# criteria be proved by `make host-test` instead of by looking at a screen.
#
# It depends on `crypto` for the dictionary identity (SHA-256 over the canonical text, which
# is what invariant 1 checks before anything renders) and on `wire` for the RT group struct
# the adapter header converts. Those are both host-and-device components, so this one builds
# unchanged in both places.
#
# It deliberately does NOT depend on `link`: nothing here knows or cares which link the
# telemetry arrived on (invariant 9).

if(ESP_PLATFORM)
    idf_component_register(
        SRCS
            "src/dictionary.cpp"
            "src/layout.cpp"
            "src/snapshot.cpp"
            "src/interpreter.cpp"
            "src/records.cpp"
            "src/sim_source.cpp"
            "src/burn_in.cpp"
            "src/identify.cpp"
            "src/settings.cpp"
        INCLUDE_DIRS "include"
        REQUIRES crypto wire
    )
    return()
endif()

obduck_host_library(obduck_gauge_ui
    src/dictionary.cpp
    src/layout.cpp
    src/snapshot.cpp
    src/interpreter.cpp
    src/records.cpp
    src/sim_source.cpp
    src/burn_in.cpp
    src/identify.cpp
    src/settings.cpp
)
target_link_libraries(obduck_gauge_ui PUBLIC obduck_crypto obduck_wire)

# The canonical dictionary the generator produces is not copied into C++ anywhere. The
# tests read the committed artifact, so a generator change that alters the canonical text
# shows up here rather than drifting silently.
get_filename_component(OBDUCK_SCHEMA_GENERATED_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../schema/generated" ABSOLUTE)

if(NOT EXISTS "${OBDUCK_SCHEMA_GENERATED_DIR}/sigdict_canonical_v1.txt")
    message(FATAL_ERROR
        "schema/generated/sigdict_canonical_v1.txt not found at ${OBDUCK_SCHEMA_GENERATED_DIR}")
endif()

# Test-only paths. The component itself never reads a file and never sees either of these.
#
# The include directory is what lets test/build_time_dictionary.cpp - and ONLY that file -
# include schema/generated/sigdict_generated.h, so a test can prove that a signal was not in
# the dictionary this binary was compiled against instead of asserting it in a comment.
add_library(obduck_gauge_ui_test_paths INTERFACE)
target_compile_definitions(obduck_gauge_ui_test_paths
    INTERFACE "OBDUCK_SCHEMA_GENERATED_DIR=\"${OBDUCK_SCHEMA_GENERATED_DIR}\""
)
target_include_directories(obduck_gauge_ui_test_paths
    INTERFACE "${OBDUCK_SCHEMA_GENERATED_DIR}"
)

obduck_add_host_test(gauge_dictionary_test
    SOURCES test/gauge_dictionary_test.cpp
    LIBRARIES obduck_gauge_ui obduck_vectors obduck_gauge_ui_test_paths
)

obduck_add_host_test(gauge_layout_test
    SOURCES test/gauge_layout_test.cpp test/build_time_dictionary.cpp
    LIBRARIES obduck_gauge_ui obduck_vectors obduck_gauge_ui_test_paths
)

obduck_add_host_test(gauge_layout_validation_test
    SOURCES test/gauge_layout_validation_test.cpp
    LIBRARIES obduck_gauge_ui obduck_vectors obduck_gauge_ui_test_paths
)

obduck_add_host_test(gauge_freshness_test
    SOURCES test/gauge_freshness_test.cpp
    LIBRARIES obduck_gauge_ui obduck_vectors obduck_gauge_ui_test_paths
)

obduck_add_host_test(gauge_sim_source_test
    SOURCES test/gauge_sim_source_test.cpp
    LIBRARIES obduck_gauge_ui obduck_vectors obduck_gauge_ui_test_paths
)

obduck_add_host_test(gauge_burn_in_test
    SOURCES test/gauge_burn_in_test.cpp
    LIBRARIES obduck_gauge_ui
)

# IdentifyGauge's pattern (D-094): its deadline, clamp and code. The drawing is fw_gauge's.
obduck_add_host_test(gauge_identify_test
    SOURCES test/gauge_identify_test.cpp
    LIBRARIES obduck_gauge_ui
)

# The settings mode (D-104): its pages, taps, timeout and "Peaks reset", on an injected clock, and
# one input a press. The drawing is gauge_render's.
obduck_add_host_test(gauge_settings_test
    SOURCES test/gauge_settings_test.cpp
    LIBRARIES obduck_gauge_ui
)

# Format 2's records (D-100): warning, peak hold and the strip, gforce and xy histories, each
# on its own and on an injected clock.
obduck_add_host_test(gauge_records_test
    SOURCES test/gauge_records_test.cpp
    LIBRARIES obduck_gauge_ui
)

# Format 2's channel logic through the interpreter, and invariants 1 and 2 for every kind and
# every channel.
obduck_add_host_test(gauge_channels_test
    SOURCES test/gauge_channels_test.cpp
    LIBRARIES obduck_gauge_ui obduck_vectors obduck_gauge_ui_test_paths
)
