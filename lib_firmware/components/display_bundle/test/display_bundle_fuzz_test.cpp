// Host fuzzing of the display bundle decoder and validator, and of the boot selection over
// mutated display slots (P1 § 5.6 items 1 and 4; docs/17 § Step 7b).
//
// The corpus is hostile on purpose: every class 17 vector (display bundle format 2) mutated by
// bit flips, byte writes, truncations, insertions, duplicated runs and splices of two vectors,
// plus uniform noise up to 36 KB, past the largest encoding. Every iteration asserts:
//
//   1. Nothing crashes or reads out of bounds. `make host-sanitize` runs this under ASan and
//      UBSan, which turns "it did not segfault" into a real claim.
//   2. Nothing allocates. Global operator new is counted around the code under test.
//   3. An accepted bundle is one the interpreter takes: validate_layout() and set_layout()
//      both accept the model the decoder produced. The decoder never yields a model the
//      renderer would refuse.
//   4. The boot selection shows only a bundle the boot rules accept, and its outcome agrees
//      with what it shows.
//
// Bounded: a fixed iteration count from a fixed seed, so a failure reproduces and the run
// stays well under a second.

#include "display_bundle_test_support.hpp"

#include "obduck/gauge_ui/interpreter.hpp"

#include "obduck_test.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <vector>

using namespace obduck::display_bundle;  // NOLINT: a test of one component's whole surface
using namespace obduck::display_bundle::test_support;  // NOLINT

using obduck::gauge_ui::DisplayLayout;
using obduck::vectors::JsonValue;

// --- allocation counting -------------------------------------------------------------------

namespace {

std::size_t g_allocation_count = 0;
bool g_counting_allocations = false;

void* counted_allocate(std::size_t size) {
    if (g_counting_allocations) {
        ++g_allocation_count;
    }
    void* memory = std::malloc(size == 0 ? 1 : size);
    if (memory == nullptr) {
        std::abort();
    }
    return memory;
}

class AllocationGuard {
public:
    AllocationGuard() {
        g_counting_allocations = true;
    }
    ~AllocationGuard() {
        g_counting_allocations = false;
    }
    AllocationGuard(const AllocationGuard&) = delete;
    AllocationGuard& operator=(const AllocationGuard&) = delete;
};

// xorshift64*, so a failure reproduces from its seed.
class Random {
public:
    explicit Random(uint64_t seed) : state_(seed == 0 ? 0x9e3779b97f4a7c15ull : seed) {}

    uint64_t next() {
        state_ ^= state_ >> 12;
        state_ ^= state_ << 25;
        state_ ^= state_ >> 27;
        return state_ * 2685821657736338717ull;
    }

    std::size_t below(std::size_t bound) {
        return static_cast<std::size_t>(next() % bound);
    }

    uint8_t byte() {
        return static_cast<uint8_t>(next() & 0xFFu);
    }

private:
    uint64_t state_;
};

// Above obduck_display_DisplayBundleV2_size, so the maximal case mutates in place and noise
// reaches past every bound.
constexpr std::size_t MAX_STREAM_BYTES = 36 * 1024;
static_assert(MAX_STREAM_BYTES > obduck_display_DisplayBundleV2_size,
              "the fuzzer's buffer holds every vector and more");

// The accepted cases come first: half the mutations start from one, so a useful share of the
// streams survive to the later steps instead of failing the decode.
std::size_t g_accepted_seeds = 0;

std::vector<std::vector<uint8_t>> corpus() {
    std::vector<std::vector<uint8_t>> out;
    const char* const sections[] = {"encode", "decode_only", "refused", "dictionary"};
    for (const char* section : sections) {
        const JsonValue& cases = fixture().root.at(section);
        for (std::size_t index = 0; index < cases.size(); index++) {
            out.push_back(hex_bytes(cases.at(index).at("hex").as_string()));
        }
        if (std::strcmp(section, "decode_only") == 0) {
            g_accepted_seeds = out.size();
        }
    }
    return out;
}

// One to three mutations of a corpus entry, in a buffer the caller owns, so the loop under
// test never allocates. Returns the mutated length.
std::size_t mutate(const std::vector<std::vector<uint8_t>>& seeds, Random& random,
                   uint8_t* out) {
    const bool from_accepted = g_accepted_seeds != 0 && random.below(2) == 0;
    const std::vector<uint8_t>& seed =
        seeds[from_accepted ? random.below(g_accepted_seeds) : random.below(seeds.size())];
    std::size_t length = seed.size();
    std::memcpy(out, seed.data(), length);
    const std::size_t rounds = 1 + random.below(3);
    for (std::size_t round = 0; round < rounds; round++) {
        switch (random.below(7)) {
            case 0:   // flip one bit
                if (length != 0) {
                    out[random.below(length)] ^= static_cast<uint8_t>(1u << random.below(8));
                }
                break;
            case 1:   // write an interesting byte
                if (length != 0) {
                    static const uint8_t interesting[] = {0x00, 0x01, 0x7F, 0x80, 0xFF, 0x08,
                                                          0x0A, 0x12, 0x1A, 0x22, 0x2A, 0x42,
                                                          0x4A, 0x10, 0x05, 0x15};
                    out[random.below(length)] = interesting[random.below(sizeof(interesting))];
                }
                break;
            case 2:   // truncate
                if (length != 0) {
                    length = random.below(length);
                }
                break;
            case 3: {   // insert random bytes
                const std::size_t count = 1 + random.below(8);
                if (length + count <= MAX_STREAM_BYTES) {
                    const std::size_t at = random.below(length + 1);
                    std::memmove(out + at + count, out + at, length - at);
                    for (std::size_t index = 0; index < count; index++) {
                        out[at + index] = random.byte();
                    }
                    length = length + count;
                }
                break;
            }
            case 4: {   // duplicate a run, which repeats fields and submessages
                if (length != 0) {
                    const std::size_t from = random.below(length);
                    const std::size_t count = 1 + random.below(length - from);
                    if (length + count <= MAX_STREAM_BYTES) {
                        const std::size_t at = random.below(length + 1);
                        std::memmove(out + at + count, out + at, length - at);
                        const std::size_t source = from < at ? from : from + count;
                        std::memmove(out + at, out + source, count);
                        length = length + count;
                    }
                }
                break;
            }
            case 5: {   // splice another vector's tail
                const std::vector<uint8_t>& other = seeds[random.below(seeds.size())];
                const std::size_t at = length == 0 ? 0 : random.below(length);
                const std::size_t from = other.empty() ? 0 : random.below(other.size());
                const std::size_t count = other.size() - from;
                if (at + count <= MAX_STREAM_BYTES) {
                    std::memcpy(out + at, other.data() + from, count);
                    length = at + count;
                }
                break;
            }
            default:   // rewrite one byte as a lying length
                if (length != 0) {
                    out[random.below(length)] = static_cast<uint8_t>(random.below(0x80));
                }
                break;
        }
    }
    return length;
}

struct Rig {
    GaugeRig gauge;
    std::unique_ptr<DecodedBundle> decoded{new DecodedBundle()};
    std::unique_ptr<DisplayLayout> layout{new DisplayLayout()};
    std::unique_ptr<DisplayLayout> chosen{new DisplayLayout()};
    std::unique_ptr<obduck::gauge_ui::LayoutInterpreter> interpreter{
        new obduck::gauge_ui::LayoutInterpreter()};
    std::vector<uint8_t> stream = std::vector<uint8_t>(MAX_STREAM_BYTES);

    BundleExpectation expectation(BundleStage stage) {
        BundleExpectation expected;
        expected.stage = stage;
        expected.device_id = gauge.device_id().data();
        expected.hardware = gauge.hardware().c_str();
        expected.manifest_format_version = FORMAT_VERSION;
        expected.panel_profile = gauge.panel();
        expected.dictionary = &fixture().dictionary;
        return expected;
    }
};

double seconds_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

}  // namespace

void* operator new(std::size_t size) {
    return counted_allocate(size);
}

void* operator new[](std::size_t size) {
    return counted_allocate(size);
}

void operator delete(void* memory) noexcept {
    std::free(memory);
}

void operator delete[](void* memory) noexcept {
    std::free(memory);
}

void operator delete(void* memory, std::size_t) noexcept {
    std::free(memory);
}

void operator delete[](void* memory, std::size_t) noexcept {
    std::free(memory);
}

// --- the fuzzers ---------------------------------------------------------------------------

OBDUCK_TEST(the_allocation_counter_itself_works) {
    g_allocation_count = 0;
    {
        AllocationGuard guard;
        volatile int* leak = new int(7);
        delete leak;
    }
    OBDUCK_CHECK(g_allocation_count >= 1);
}

OBDUCK_TEST(the_decoder_and_validator_survive_mutated_vectors_and_noise) {
    const std::vector<std::vector<uint8_t>> seeds = corpus();
    OBDUCK_CHECK(seeds.size() > 50);
    Rig rig;
    const BundleExpectation install = rig.expectation(BundleStage::INSTALL);
    const BundleExpectation boot = rig.expectation(BundleStage::BOOT);
    Random random(0x0BD0C0DE14ull);

    constexpr std::size_t MUTATIONS = 36000;
    constexpr std::size_t NOISE = 400;
    std::size_t accepted = 0;
    std::size_t refused = 0;
    std::size_t install_not_boot = 0;
    std::size_t renderer_refused = 0;

    g_allocation_count = 0;
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t iteration = 0; iteration < MUTATIONS + NOISE; iteration++) {
        std::size_t length = 0;
        if (iteration < MUTATIONS) {
            length = mutate(seeds, random, rig.stream.data());
        } else {
            length = random.below(MAX_STREAM_BYTES + 1);
            for (std::size_t index = 0; index < length; index++) {
                rig.stream[index] = random.byte();
            }
        }

        AllocationGuard guard;
        const BundleVerdict at_install =
            check_bundle(rig.stream.data(), length, install, *rig.decoded, *rig.layout);
        if (at_install.ok()) {
            accepted++;
            if (!obduck::gauge_ui::validate_layout(*rig.layout).ok() ||
                !rig.interpreter->set_layout(*rig.layout).ok()) {
                renderer_refused++;
            }
        } else {
            refused++;
        }
        const BundleVerdict at_boot =
            check_bundle(rig.stream.data(), length, boot, *rig.decoded, *rig.layout);
        if (at_boot.ok() && !rig.interpreter->set_layout(*rig.layout).ok()) {
            renderer_refused++;
        }
        // Boot runs a subset of the install steps: whatever installs also boots.
        if (at_install.ok() && !at_boot.ok()) {
            install_not_boot++;
        }
    }
    const double elapsed = seconds_since(start);
    std::printf("  decoder fuzz: %zu streams, %zu accepted, %zu refused, %.3f s\n",
                MUTATIONS + NOISE, accepted, refused, elapsed);

    OBDUCK_CHECK_EQ(g_allocation_count, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(renderer_refused, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(install_not_boot, static_cast<std::size_t>(0));
    // Both outcomes must be exercised, or the fuzzer tests only one path.
    OBDUCK_CHECK(accepted > 300);
    OBDUCK_CHECK(refused > 10000);
}

OBDUCK_TEST(the_boot_selection_shows_only_bundles_the_boot_rules_accept) {
    const std::vector<std::vector<uint8_t>> seeds = corpus();
    Rig rig;
    const BundleExpectation boot = rig.expectation(BundleStage::BOOT);
    Random random(0x0BD0B007ull);
    DisplaySlotStore raw(rig.gauge.slots(), rig.gauge.workspace().slot_work,
                         sizeof(rig.gauge.workspace().slot_work));

    constexpr std::size_t ROUNDS = 3500;
    std::size_t shown = 0;
    std::size_t fell_back = 0;
    std::size_t built_in = 0;
    std::size_t wrong = 0;
    std::size_t allocations = 0;
    std::vector<uint8_t> second(MAX_STREAM_BYTES);
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t round = 0; round < ROUNDS; round++) {
        // Two mutated payloads, each behind a digest that verifies, so the boot rules - not the
        // slot integrity check - are what is under test. Sometimes a slot is left torn.
        const std::size_t first_length =
            std::min(mutate(seeds, random, rig.stream.data()), raw.max_payload());
        const std::size_t second_length =
            std::min(mutate(seeds, random, second.data()), raw.max_payload());
        const uint32_t first_sequence = static_cast<uint32_t>(1 + random.below(4));
        const uint32_t second_sequence = static_cast<uint32_t>(1 + random.below(4));
        raw.write(0, rig.stream.data(), first_length, first_sequence, 1);
        raw.write(1, second.data(), second_length, second_sequence, 1);
        if (random.below(8) == 0) {
            rig.gauge.slots().raw(static_cast<uint8_t>(random.below(2)))[random.below(64)] ^= 0x10u;
        }

        g_allocation_count = 0;
        bool has_layout = false;
        uint32_t outcome = 0;
        bool built_in_layout = false;
        uint8_t in_use = DISPLAY_SLOT_NONE;
        {
            AllocationGuard guard;
            DisplayBundleStore store(rig.gauge.slots(), rig.gauge.workspace());
            has_layout = store.select_at_boot(rig.gauge.target(), *rig.chosen);
            outcome = store.boot_outcome();
            built_in_layout = store.built_in_layout();
            in_use = store.in_use_slot();
        }
        allocations += g_allocation_count;

        if (has_layout) {
            shown++;
            // What was shown re-checks as accepted from flash, and the renderer takes it.
            const SlotInfo info = raw.inspect(in_use);
            std::vector<uint8_t>& scratch = rig.stream;
            const bool readable =
                info.valid && raw.read_payload(in_use, info.length, scratch.data(), scratch.size());
            const bool accepted = readable && check_bundle(scratch.data(), info.length, boot,
                                                           *rig.decoded, *rig.layout)
                                                  .ok();
            const bool renders = rig.interpreter->set_layout(*rig.chosen).ok();
            const bool outcome_ok = outcome == obduck::usb_protocol::OBJECT_BOOT_OUTCOME_ACTIVE ||
                                    outcome == obduck::usb_protocol::OBJECT_BOOT_OUTCOME_FELL_BACK;
            if (!accepted || !renders || !outcome_ok || built_in_layout) {
                wrong++;
            }
            if (outcome == obduck::usb_protocol::OBJECT_BOOT_OUTCOME_FELL_BACK) {
                fell_back++;
            }
        } else {
            built_in++;
            const bool outcome_ok = outcome == obduck::usb_protocol::OBJECT_BOOT_OUTCOME_REFUSED ||
                                    outcome == obduck::usb_protocol::OBJECT_BOOT_OUTCOME_NONE;
            if (!outcome_ok || !built_in_layout || in_use != DISPLAY_SLOT_NONE) {
                wrong++;
            }
        }
    }
    const double elapsed = seconds_since(start);
    std::printf("  boot fuzz: %zu boots, %zu shown (%zu fell back), %zu built-in, %.3f s\n",
                ROUNDS, shown, fell_back, built_in, elapsed);

    OBDUCK_CHECK_EQ(allocations, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(wrong, static_cast<std::size_t>(0));
    OBDUCK_CHECK(shown > 100);
    OBDUCK_CHECK(fell_back > 10);
    OBDUCK_CHECK(built_in > 100);
}
