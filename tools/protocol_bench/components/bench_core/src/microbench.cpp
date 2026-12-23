#include "obduck/bench/microbench.hpp"

#include "obduck/bench/vector_corpus.hpp"
#include "obduck/crypto/crypto.hpp"
#include "obduck/wire/frame.hpp"
#include "obduck/wire/nonce.hpp"
#include "obduck/wire/rt.hpp"

#include <algorithm>
#include <cstring>

namespace obduck {
namespace bench {

namespace {

uint32_t g_encode[MAX_BENCH_ITERATIONS];
uint32_t g_seal[MAX_BENCH_ITERATIONS];
uint32_t g_open[MAX_BENCH_ITERATIONS];
uint32_t g_decode[MAX_BENCH_ITERATIONS];

uint8_t g_body[wire::MAX_PLAINTEXT_BYTES];
uint8_t g_frame[wire::MAX_FRAME_BYTES];
uint8_t g_plain[wire::MAX_PLAINTEXT_BYTES];

uint32_t zero_clock() {
    return 0;
}

// A t_us on which slot 15 is NaN, 14 is +Inf and 13 is -0.0: 97, 89 and 83 are prime, so
// their product in milliseconds is the first such instant.
constexpr uint64_t SPECIAL_T_US = 97ull * 89ull * 83ull * 1000ull;

void build_case(BenchCase bench_case, BuiltFrame& frame, wire::NetHeader& header) {
    header = wire::NetHeader();
    header.src = ADDRESS_A;
    header.dst = wire::ADDRESS_BROADCAST;
    header.plane = static_cast<uint8_t>(wire::Plane::RT);
    header.epoch = 1;
    header.counter = 0;
    const uint64_t t_us = 123456789ull;
    switch (bench_case) {
        case BenchCase::ZERO:
            build_frame(Shape::ZERO, t_us, 0, frame);
            break;
        case BenchCase::ONE:
            build_frame(Shape::ONE, t_us, 0, frame);
            break;
        case BenchCase::EIGHT_SPARSE:
            build_frame(Shape::EIGHT, t_us, 0, frame);
            break;
        case BenchCase::SIXTEEN_FULL:
            build_frame(Shape::SIXTEEN, t_us, 0, frame);
            break;
        case BenchCase::SIXTEEN_THREE_GROUPS:
            build_frame(Shape::SIXTEEN_THREE, t_us, 0, frame);
            break;
        case BenchCase::WORST:
            build_frame(Shape::WORST, t_us, 0, frame);
            break;
        case BenchCase::MAX_FRAME:
            build_frame(Shape::MAX_FRAME, t_us, 0, frame);
            break;
        case BenchCase::SPECIAL_FLOATS:
            build_frame(Shape::SIXTEEN, SPECIAL_T_US, 0, frame);
            break;
        case BenchCase::COUNTER_EPOCH_LIMITS:
            build_frame(Shape::SIXTEEN, t_us, 0, frame);
            header.epoch = wire::EPOCH_MAX;
            header.counter = wire::COUNTER_MAX;
            break;
    }
}

bool same_values(const wire::RtGroup& left, const wire::RtGroup& right) {
    if (left.present != right.present || left.age_ms != right.age_ms) {
        return false;
    }
    for (std::size_t slot = 0; slot < wire::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        if (wire::rt_slot_present(left.present, slot) &&
            std::memcmp(&left.values[slot], &right.values[slot], sizeof(float)) != 0) {
            return false;
        }
    }
    return true;
}

}  // namespace

uint32_t nearest_rank(const uint32_t* sorted, std::size_t count, uint32_t per_mille) {
    if (sorted == nullptr || count == 0) {
        return 0;
    }
    // rank = ceil(count * q), 1-based.
    std::size_t rank = (count * per_mille + 999) / 1000;
    if (rank == 0) {
        rank = 1;
    }
    if (rank > count) {
        rank = count;
    }
    return sorted[rank - 1];
}

Summary summarize(uint32_t* samples, std::size_t count) {
    Summary summary;
    if (samples == nullptr || count == 0) {
        return summary;
    }
    std::sort(samples, samples + count);
    summary.count = static_cast<uint32_t>(count);
    summary.minimum = samples[0];
    summary.maximum = samples[count - 1];
    summary.p50 = nearest_rank(samples, count, 500);
    summary.p95 = nearest_rank(samples, count, 950);
    summary.p99 = nearest_rank(samples, count, 990);
    for (std::size_t index = 0; index < count; index = index + 1) {
        summary.sum = summary.sum + samples[index];
    }
    return summary;
}

const char* bench_case_name(BenchCase bench_case) {
    switch (bench_case) {
        case BenchCase::ZERO:
            return "zero";
        case BenchCase::ONE:
            return "one";
        case BenchCase::EIGHT_SPARSE:
            return "eight_sparse";
        case BenchCase::SIXTEEN_FULL:
            return "sixteen_full";
        case BenchCase::SIXTEEN_THREE_GROUPS:
            return "sixteen_three_groups";
        case BenchCase::WORST:
            return "worst_eight_groups";
        case BenchCase::MAX_FRAME:
            return "max_frame";
        case BenchCase::SPECIAL_FLOATS:
            return "special_floats";
        case BenchCase::COUNTER_EPOCH_LIMITS:
            return "counter_epoch_limits";
    }
    return "unknown";
}

MicrobenchResult run_microbench(BenchCase bench_case, uint32_t iterations, CycleClock clock) {
    MicrobenchResult result;
    result.bench_case = bench_case;
    if (clock == nullptr) {
        clock = &zero_clock;
    }
    if (iterations > MAX_BENCH_ITERATIONS) {
        iterations = MAX_BENCH_ITERATIONS;
    }
    if (iterations == 0) {
        iterations = 1;
    }

    crypto::AeadKey key = {};
    std::memcpy(key.data(), corpus::IDENTITY_BROADCAST_KEY, key.size());

    BuiltFrame frame;
    wire::NetHeader header;
    build_case(bench_case, frame, header);

    for (uint32_t index = 0; index < iterations; index = index + 1) {
        std::size_t body_length = 0;
        const uint32_t encode_start = clock();
        const bool encoded = encode_frame(frame, g_body, sizeof(g_body), body_length);
        const uint32_t encode_end = clock();

        std::size_t frame_length = 0;
        const uint32_t seal_start = clock();
        const bool sealed = encoded &&
                            wire::protect_frame(key, header, g_body, body_length, g_frame,
                                                sizeof(g_frame), frame_length) ==
                                wire::ProtectStatus::OK;
        const uint32_t seal_end = clock();

        wire::NetHeader opened;
        std::size_t plain_length = 0;
        const uint32_t open_start = clock();
        const bool authentic = sealed &&
                               wire::open_frame(key, g_frame, frame_length, opened, g_plain,
                                                sizeof(g_plain), plain_length) ==
                                   wire::OpenStatus::OK;
        const uint32_t open_end = clock();

        // Decode is the whole of what a receiver does with the body: parse, then read every
        // group out.
        bool decoded = false;
        bool values_ok = true;
        const uint32_t decode_start = clock();
        wire::RtReader reader;
        if (authentic && reader.parse(g_plain, plain_length) == wire::RtDecodeStatus::OK) {
            decoded = true;
            for (std::size_t group = 0; group < reader.group_count(); group = group + 1) {
                wire::RtGroup out;
                reader.group_at(group, out);
                if (!same_values(out, frame.groups[group])) {
                    values_ok = false;
                }
            }
        }
        const uint32_t decode_end = clock();

        g_encode[index] = encode_end - encode_start;
        g_seal[index] = seal_end - seal_start;
        g_open[index] = open_end - open_start;
        g_decode[index] = decode_end - decode_start;

        const bool round_trip = decoded && values_ok && plain_length == body_length &&
                                std::memcmp(g_plain, g_body, body_length) == 0 &&
                                reader.group_count() == frame.group_count;
        if (!round_trip) {
            result.mismatches = result.mismatches + 1;
        }
        result.body_bytes = body_length;
        result.frame_bytes = frame_length;
    }

    result.iterations = iterations;
    result.encode = summarize(g_encode, iterations);
    result.seal = summarize(g_seal, iterations);
    result.open = summarize(g_open, iterations);
    result.decode = summarize(g_decode, iterations);
    return result;
}

}  // namespace bench
}  // namespace obduck
