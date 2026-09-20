# Host-only test harness. Never built for an ESP-IDF target: it is not a component and is
# not reachable from lib_firmware/components/.

add_library(obduck_test_main STATIC obduck_test_main.cpp)
target_include_directories(obduck_test_main PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(obduck_test_main PUBLIC cxx_std_17)
target_compile_options(obduck_test_main PRIVATE ${OBDUCK_HOST_WARNINGS})
