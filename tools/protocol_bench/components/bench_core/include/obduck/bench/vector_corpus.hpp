#pragma once

// The committed radio test vectors, as C++ tables a board can run.
//
// The data is generated at build time by tools/protocol_bench/gen_vectors.py from
// schema/testvectors/, never committed and never edited, so these tables are the JSON files
// and cannot drift from them. rollout/PROTOCOL-BENCH.md: "The host firmware runner and both
// boards pass the same semantic and boundary vectors." The host build runs run_corpus() in
// bench_core_test; each board runs it at boot and prints the result.
//
// The IDENTITY_ values are the vectors' PUBLIC test keys and IDs - the bench's "test project
// group key" and "test pair root". Test equipment only: no product build reaches this
// component (D-060).

#include "obduck/beacon/beacon.hpp"
#include "obduck/wire/frame.hpp"
#include "obduck/wire/replay.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bench {
namespace corpus {

struct Bytes {
    const uint8_t* data;
    std::size_t length;
};

// Class 1.
struct NonceCase {
    const char* name;
    uint8_t src;
    uint16_t epoch;
    uint32_t counter;
    uint8_t nonce[12];
};

// Class 2.
struct AeadFrameCase {
    const char* name;
    uint8_t key[32];
    uint8_t header[12];
    Bytes plaintext;
    Bytes frame;
};

struct AeadReferenceCase {
    const char* name;
    uint8_t key[32];
    uint8_t nonce[12];
    Bytes aad;
    Bytes plaintext;
    Bytes ciphertext;
    uint8_t tag[16];
};

struct AeadNegativeCase {
    const char* name;
    uint8_t key[32];
    Bytes frame;
    wire::OpenStatus expected;
};

// Classes 3 to 5. Values are bit patterns, indexed by slot: NaN does not equal itself.
struct RtGroupCase {
    uint16_t age_ms;
    uint16_t present;
    uint32_t value_bits[16];
};

struct RtEncodeCase {
    const char* name;
    // 3, 4 or 5: which file, and so which docs/14 class, the case came from.
    uint8_t wire_class;
    uint8_t dict_id;
    uint8_t topic_id;
    uint64_t t_us;
    const RtGroupCase* groups;
    std::size_t group_count;
    Bytes body;
};

struct RtRejectCase {
    const char* name;
    Bytes body;
};

struct RtTolerateCase {
    const char* name;
    Bytes body;
    std::size_t consumed;
};

struct RtTimeRejectCase {
    const char* name;
    uint64_t t_us;
};

// Class 6.
struct ReplayStep {
    uint8_t src;
    uint16_t epoch;
    uint32_t counter;
    wire::ReplayVerdict expected;
};

struct ReplaySequence {
    const char* name;
    const ReplayStep* steps;
    std::size_t step_count;
};

// Class 7.
struct KdfCase {
    uint8_t pair_root[32];
    uint8_t project_id[16];
    uint8_t low_id[16];
    uint8_t high_id[16];
    uint8_t salt[32];
    uint8_t prk[32];
    uint8_t ctl_low_to_high[32];
    uint8_t ctl_high_to_low[32];
    uint8_t espnow_lmk[16];
    uint8_t join_low_to_high[32];
    uint8_t join_high_to_low[32];
};

// Class 8. `frame` is the body protected under IDENTITY_BROADCAST_KEY.
struct BeaconCase {
    const char* name;
    uint8_t kind;
    Bytes body;
    Bytes frame;
};

struct BeaconDecodeFailure {
    const char* name;
    uint8_t kind;
    Bytes body;
    beacon::DecodeStatus expected;
};

struct BeaconVerdictCase {
    const char* name;
    Bytes body;
    beacon::ProjectBeaconVerdict expected;
};

extern const NonceCase NONCE_CASES[];
extern const std::size_t NONCE_CASES_COUNT;
extern const AeadFrameCase AEAD_FRAME_CASES[];
extern const std::size_t AEAD_FRAME_CASES_COUNT;
extern const AeadReferenceCase AEAD_REFERENCE_CASES[];
extern const std::size_t AEAD_REFERENCE_CASES_COUNT;
extern const AeadNegativeCase AEAD_NEGATIVE_CASES[];
extern const std::size_t AEAD_NEGATIVE_CASES_COUNT;
extern const RtEncodeCase RT_ENCODE_CASES[];
extern const std::size_t RT_ENCODE_CASES_COUNT;
extern const RtRejectCase RT_REJECT_CASES[];
extern const std::size_t RT_REJECT_CASES_COUNT;
extern const RtTolerateCase RT_TOLERATE_CASES[];
extern const std::size_t RT_TOLERATE_CASES_COUNT;
extern const RtTimeRejectCase RT_TIME_REJECT_CASES[];
extern const std::size_t RT_TIME_REJECT_CASES_COUNT;
extern const ReplaySequence REPLAY_SEQUENCES[];
extern const std::size_t REPLAY_SEQUENCES_COUNT;
extern const KdfCase KDF_CASES[];
extern const std::size_t KDF_CASES_COUNT;
extern const BeaconCase BEACON_CASES[];
extern const std::size_t BEACON_CASES_COUNT;
extern const BeaconDecodeFailure BEACON_DECODE_FAILURES[];
extern const std::size_t BEACON_DECODE_FAILURES_COUNT;
extern const BeaconVerdictCase BEACON_VERDICT_CASES[];
extern const std::size_t BEACON_VERDICT_CASES_COUNT;

// Class 13: one ctl fragment, and the bytes an encoder writes for what it parses to.
struct CtlFrameCase {
    const char* name;
    Bytes raw;
    Bytes canonical;
};

struct CtlRefusalCase {
    const char* name;
    Bytes raw;
};

extern const CtlFrameCase CTL_FRAME_CASES[];
extern const std::size_t CTL_FRAME_CASES_COUNT;
extern const CtlRefusalCase CTL_REFUSAL_CASES[];
extern const std::size_t CTL_REFUSAL_CASES_COUNT;

extern const uint8_t IDENTITY_BROADCAST_KEY[32];
extern const uint8_t IDENTITY_FOREIGN_KEY[32];
extern const uint8_t IDENTITY_PROJECT_ID[16];
extern const uint8_t IDENTITY_HUB_DEVICE_ID[16];
extern const uint8_t IDENTITY_PEER_DEVICE_ID[16];
extern const uint8_t IDENTITY_PAIR_ROOT[32];
extern const uint8_t IDENTITY_DICTIONARY_SHA256[32];
extern const uint32_t IDENTITY_PROJECT_REVISION;
extern const uint8_t IDENTITY_CHANNEL;
extern const uint8_t IDENTITY_STATUS_BOOT_NONCE[16];

// One result per wire-format vector class: 1 to 8, then 13, the ctl fragment framing.
constexpr std::size_t CORPUS_CLASS_COUNT = 9;

struct ClassResult {
    uint8_t wire_class = 0;
    const char* label = "";
    uint32_t passed = 0;
    uint32_t failed = 0;
    // The first failing case, for the record that says which one; nullptr when none.
    const char* first_failure = nullptr;
};

struct CorpusReport {
    ClassResult classes[CORPUS_CLASS_COUNT];

    uint32_t total_passed() const;
    uint32_t total_failed() const;
};

// Runs every case through the real codecs: wire, beacon, pair_keys and crypto. Stack and
// static buffers only. Key derivation allocates inside mbedTLS, so a board runs this before
// steady state, at boot.
CorpusReport run_corpus();

}  // namespace corpus
}  // namespace bench
}  // namespace obduck
