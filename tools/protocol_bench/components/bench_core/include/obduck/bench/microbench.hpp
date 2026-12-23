#pragma once

// The codec and protected-packet microbenchmarks rollout/PROTOCOL-BENCH.md lists: for each
// body in the corpus, its RT body size, its complete protected size, and the time to
// encode, to seal, to authenticate and decrypt, and to decode - reported as p50, p95, p99
// and maximum, which is how the acceptance gate is stated.
//
// One board is enough for these. Every iteration also checks the round trip, so a fast
// wrong answer is a failure and not a good number.

#include "obduck/bench/bench.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bench {

// Nearest-rank percentiles over a sample, which is sorted in place. No allocation.
struct Summary {
    uint32_t count = 0;
    uint32_t minimum = 0;
    uint32_t p50 = 0;
    uint32_t p95 = 0;
    uint32_t p99 = 0;
    uint32_t maximum = 0;
    uint64_t sum = 0;
};

Summary summarize(uint32_t* samples, std::size_t count);

// The nearest-rank value at `per_mille` / 1000 of a sorted sample.
uint32_t nearest_rank(const uint32_t* sorted, std::size_t count, uint32_t per_mille);

using CycleClock = uint32_t (*)();

enum class BenchCase : uint8_t {
    ZERO = 0,
    ONE = 1,
    EIGHT_SPARSE = 2,
    SIXTEEN_FULL = 3,
    SIXTEEN_THREE_GROUPS = 4,
    WORST = 5,
    MAX_FRAME = 6,
    // Sixteen values on an instant where NaN, +Inf and -0.0 are all present.
    SPECIAL_FLOATS = 7,
    // Sixteen values under a header at the counter's last issuable value and the last epoch.
    COUNTER_EPOCH_LIMITS = 8
};

constexpr std::size_t BENCH_CASE_COUNT = 9;

const char* bench_case_name(BenchCase bench_case);

constexpr std::size_t MAX_BENCH_ITERATIONS = 1000;

struct MicrobenchResult {
    BenchCase bench_case = BenchCase::ZERO;
    std::size_t body_bytes = 0;
    std::size_t frame_bytes = 0;
    uint32_t iterations = 0;
    // Round trips that did not reproduce the body or its values exactly.
    uint32_t mismatches = 0;
    // Cycles per stage.
    Summary encode;
    Summary seal;
    Summary open;
    Summary decode;
};

// Runs one case `iterations` times (at most MAX_BENCH_ITERATIONS), timing each stage with
// `clock`. Static sample buffers: not reentrant.
MicrobenchResult run_microbench(BenchCase bench_case, uint32_t iterations, CycleClock clock);

}  // namespace bench
}  // namespace obduck
