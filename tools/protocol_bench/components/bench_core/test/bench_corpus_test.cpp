// The generated vector tables, run through the same runner the boards run at boot.
//
// rollout/PROTOCOL-BENCH.md: "The host firmware runner and both boards pass the same
// semantic and boundary vectors." This is the host half of that sentence, executing the
// exact code path a board executes, over tables generated from schema/testvectors/.

#include "obduck/bench/vector_corpus.hpp"

#include "obduck/vectors/hex.hpp"
#include "obduck/vectors/json.hpp"
#include "obduck/vectors/vector_file.hpp"

#include "obduck_test.hpp"

#include <string>

namespace {

namespace corpus = obduck::bench::corpus;
using obduck::vectors::hex_from_bytes;
using obduck::vectors::JsonValue;
using obduck::vectors::load_vector;

OBDUCK_TEST(every_class_of_the_generated_corpus_passes_on_the_host) {
    const corpus::CorpusReport report = corpus::run_corpus();
    for (const corpus::ClassResult& result : report.classes) {
        if (result.failed != 0) {
            std::printf("      class %u (%s) failed %u, first %s\n", result.wire_class,
                        result.label, result.failed,
                        result.first_failure == nullptr ? "-" : result.first_failure);
        }
        OBDUCK_CHECK_EQ(result.failed, static_cast<uint32_t>(0));
        OBDUCK_CHECK(result.passed > 0);
    }
    OBDUCK_CHECK_EQ(report.total_failed(), static_cast<uint32_t>(0));
}

// Every case in the files is in the tables: a generator that dropped cases would pass
// vacuously, so the counts are taken from the JSON, not from the tables.
OBDUCK_TEST(the_tables_hold_every_case_the_vector_files_hold) {
    const JsonValue nonce = load_vector("radio_nonce_v1.json");
    const JsonValue aead = load_vector("radio_aead_v1.json");
    const JsonValue body = load_vector("radio_rt_body_v1.json");
    const JsonValue floats = load_vector("radio_rt_float_v1.json");
    const JsonValue time = load_vector("radio_rt_time_v1.json");
    const JsonValue replay = load_vector("radio_replay_v1.json");
    const JsonValue beacon = load_vector("radio_beacon_v1.json");

    OBDUCK_CHECK_EQ(corpus::NONCE_CASES_COUNT, nonce.at("cases").size());
    OBDUCK_CHECK_EQ(corpus::AEAD_FRAME_CASES_COUNT, aead.at("frames").size());
    OBDUCK_CHECK_EQ(corpus::AEAD_NEGATIVE_CASES_COUNT, aead.at("negative").size());
    OBDUCK_CHECK_EQ(corpus::RT_ENCODE_CASES_COUNT,
                    body.at("cases").size() + floats.at("cases").size() + time.at("cases").size());
    OBDUCK_CHECK_EQ(corpus::RT_REJECT_CASES_COUNT, body.at("rejected").size());
    OBDUCK_CHECK_EQ(corpus::RT_TOLERATE_CASES_COUNT, body.at("tolerated").size());
    OBDUCK_CHECK_EQ(corpus::RT_TIME_REJECT_CASES_COUNT, time.at("rejected").size());
    OBDUCK_CHECK_EQ(corpus::REPLAY_SEQUENCES_COUNT, replay.at("sequences").size());
    OBDUCK_CHECK_EQ(corpus::BEACON_DECODE_FAILURES_COUNT, beacon.at("decode_failures").size());
    OBDUCK_CHECK_EQ(corpus::BEACON_VERDICT_CASES_COUNT, beacon.at("project_beacon_verdicts").size());

    const corpus::CorpusReport report = corpus::run_corpus();
    // Classes 3 to 5 are the step-4 exit's RT vectors; each must have run every case.
    OBDUCK_CHECK_EQ(report.classes[2].passed,
                    static_cast<uint32_t>(body.at("cases").size() + body.at("rejected").size() +
                                          body.at("tolerated").size()));
    OBDUCK_CHECK_EQ(report.classes[3].passed, static_cast<uint32_t>(floats.at("cases").size()));
    OBDUCK_CHECK_EQ(report.classes[4].passed,
                    static_cast<uint32_t>(time.at("cases").size() + time.at("rejected").size()));
}

OBDUCK_TEST(class_13_runs_every_ctl_frame_and_refusal_the_vector_file_holds) {
    const JsonValue ctl = load_vector("radio_ctl_fragment_v1.json");
    OBDUCK_CHECK_EQ(corpus::CTL_FRAME_CASES_COUNT, ctl.at("frames").size());
    OBDUCK_CHECK_EQ(corpus::CTL_REFUSAL_CASES_COUNT, ctl.at("refusals").size());

    const corpus::CorpusReport report = corpus::run_corpus();
    const corpus::ClassResult& result = report.classes[corpus::CORPUS_CLASS_COUNT - 1];
    OBDUCK_CHECK_EQ(static_cast<int>(result.wire_class), 13);
    OBDUCK_CHECK_EQ(result.failed, static_cast<uint32_t>(0));
    OBDUCK_CHECK_EQ(result.passed,
                    static_cast<uint32_t>(ctl.at("frames").size() + ctl.at("refusals").size()));
}

OBDUCK_TEST(the_bench_identity_is_the_vectors_public_test_material) {
    const JsonValue beacon = load_vector("radio_beacon_v1.json");
    const JsonValue kdf = load_vector("pair_root_kdf_v1.json");
    const JsonValue aead = load_vector("radio_aead_v1.json");

    OBDUCK_CHECK_EQ(hex_from_bytes(corpus::IDENTITY_BROADCAST_KEY, 32),
                    beacon.at("broadcast_key_hex").as_string());
    OBDUCK_CHECK_EQ(hex_from_bytes(corpus::IDENTITY_FOREIGN_KEY, 32),
                    aead.at("frames").at(0).at("key_hex").as_string());
    OBDUCK_CHECK_EQ(hex_from_bytes(corpus::IDENTITY_PROJECT_ID, 16),
                    kdf.at("inputs").at("project_id_hex").as_string());
    OBDUCK_CHECK_EQ(hex_from_bytes(corpus::IDENTITY_HUB_DEVICE_ID, 16),
                    kdf.at("inputs").at("low_id_hex").as_string());
    OBDUCK_CHECK_EQ(hex_from_bytes(corpus::IDENTITY_PEER_DEVICE_ID, 16),
                    kdf.at("inputs").at("high_id_hex").as_string());
    OBDUCK_CHECK_EQ(hex_from_bytes(corpus::IDENTITY_PAIR_ROOT, 32),
                    kdf.at("inputs").at("pair_root_hex").as_string());
    OBDUCK_CHECK_EQ(hex_from_bytes(corpus::IDENTITY_DICTIONARY_SHA256, 32),
                    beacon.at("expectation").at("signal_dictionary_sha256_hex").as_string());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(corpus::IDENTITY_PROJECT_REVISION),
                    beacon.at("expectation").at("project_revision").as_uint64());
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(corpus::IDENTITY_CHANNEL),
                    beacon.at("expectation").at("espnow_channel").as_uint64());
}

}  // namespace
