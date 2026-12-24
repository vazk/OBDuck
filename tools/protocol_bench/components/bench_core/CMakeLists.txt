# Component: bench_core - the protocol bench's logic, host-tested (rollout/PROTOCOL-BENCH.md).
#
# TEST EQUIPMENT, NOT A PRODUCT. It lives under tools/protocol_bench/ rather than
# lib_firmware/components/ so that no product build can find it: fw_hub, fw_gauge and
# fw_bridge search lib_firmware/components only. It carries the committed vectors' PUBLIC
# test keys, which no product may link (D-060); tools/tests/test_protocol_bench.py checks
# that no product build names this directory.
#
# The vector tables are generated at build time from schema/testvectors/ by
# tools/protocol_bench/gen_vectors.py into this component's build directory. Nothing
# generated is committed, so the boards run exactly the JSON the host tests read.

set(BENCH_CORE_SOURCES
    "src/bench.cpp"
    "src/command.cpp"
    "src/ctl_driver.cpp"
    "src/ctl_roles.cpp"
    "src/fault_link.cpp"
    "src/microbench.cpp"
    "src/records.cpp"
    "src/validator.cpp"
    "src/vector_corpus.cpp"
    "src/vector_runner.cpp"
)

get_filename_component(BENCH_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
set(BENCH_VECTOR_DIR "${BENCH_REPO_ROOT}/schema/testvectors")
set(BENCH_GENERATOR "${BENCH_REPO_ROOT}/tools/protocol_bench/gen_vectors.py")
set(BENCH_VECTOR_FILES
    "${BENCH_VECTOR_DIR}/radio_nonce_v1.json"
    "${BENCH_VECTOR_DIR}/radio_aead_v1.json"
    "${BENCH_VECTOR_DIR}/radio_rt_body_v1.json"
    "${BENCH_VECTOR_DIR}/radio_rt_float_v1.json"
    "${BENCH_VECTOR_DIR}/radio_rt_time_v1.json"
    "${BENCH_VECTOR_DIR}/radio_replay_v1.json"
    "${BENCH_VECTOR_DIR}/pair_root_kdf_v1.json"
    "${BENCH_VECTOR_DIR}/radio_beacon_v1.json"
    "${BENCH_VECTOR_DIR}/radio_ctl_fragment_v1.json"
)
set(BENCH_VECTOR_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/bench_vectors_data.inc")

if(ESP_PLATFORM)
    idf_component_register(
        SRCS ${BENCH_CORE_SOURCES}
        INCLUDE_DIRS "include"
        REQUIRES radio_session wire beacon pair_keys crypto link ctl_transport ctl_dispatch
            radio_runner boot_identity nanopb
    )
    idf_build_get_property(BENCH_PYTHON PYTHON)
    add_custom_command(
        OUTPUT "${BENCH_VECTOR_OUTPUT}"
        COMMAND "${BENCH_PYTHON}" "${BENCH_GENERATOR}" --vectors "${BENCH_VECTOR_DIR}" --out "${BENCH_VECTOR_OUTPUT}"
        DEPENDS "${BENCH_GENERATOR}" ${BENCH_VECTOR_FILES}
        COMMENT "Generating the bench's vector tables from schema/testvectors/"
        VERBATIM
    )
    add_custom_target(bench_core_vectors DEPENDS "${BENCH_VECTOR_OUTPUT}")
    add_dependencies(${COMPONENT_LIB} bench_core_vectors)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    set_source_files_properties("src/vector_corpus.cpp" PROPERTIES OBJECT_DEPENDS "${BENCH_VECTOR_OUTPUT}")
    return()
endif()

# --------------------------------------------------------------------------------------
# Host build, reached from lib_firmware/CMakeLists.txt.
# --------------------------------------------------------------------------------------

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_command(
    OUTPUT "${BENCH_VECTOR_OUTPUT}"
    COMMAND "${Python3_EXECUTABLE}" "${BENCH_GENERATOR}" --vectors "${BENCH_VECTOR_DIR}" --out "${BENCH_VECTOR_OUTPUT}"
    DEPENDS "${BENCH_GENERATOR}" ${BENCH_VECTOR_FILES}
    COMMENT "Generating the bench's vector tables from schema/testvectors/"
    VERBATIM
)

obduck_host_library(obduck_bench_core ${BENCH_CORE_SOURCES} "${BENCH_VECTOR_OUTPUT}")
target_include_directories(obduck_bench_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(obduck_bench_core PUBLIC obduck_radio_session obduck_wire obduck_beacon
    obduck_pair_keys obduck_crypto obduck_link obduck_ctl_transport obduck_ctl_dispatch
    obduck_radio_runner obduck_boot_identity)

obduck_add_host_test(bench_core_test
    SOURCES test/bench_core_test.cpp
    LIBRARIES obduck_bench_core obduck_link_loopback obduck_epoch_store
)

obduck_add_host_test(bench_validator_test
    SOURCES test/bench_validator_test.cpp
    LIBRARIES obduck_bench_core
)

obduck_add_host_test(bench_corpus_test
    SOURCES test/bench_corpus_test.cpp
    LIBRARIES obduck_bench_core obduck_vectors
)

# The ctl roles over two radio sessions, runners and transports on link_loopback, with
# ctl_dispatch answering. It compares what the driver prints with the committed transcripts
# that tools/tests/test_protocol_bench.py feeds to bench.py's gates, so the record format is one
# contract tested from both ends; a changed transcript is written to the build directory.
obduck_add_host_test(bench_ctl_test
    SOURCES test/bench_ctl_test.cpp
    LIBRARIES obduck_bench_core obduck_link_loopback obduck_epoch_store
)
target_compile_definitions(bench_ctl_test PRIVATE
    "BENCH_CTL_TRANSCRIPT_DIR=\"${CMAKE_CURRENT_LIST_DIR}/test\""
    "BENCH_CTL_OUTPUT_DIR=\"${CMAKE_CURRENT_BINARY_DIR}\""
)
