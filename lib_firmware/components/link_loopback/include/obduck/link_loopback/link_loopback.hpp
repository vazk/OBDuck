#pragma once

// link_loopback: an in-memory Link used by host tests.
//
// This is the link that makes PROJECT.md invariant 9 pay off. Code above the link layer is
// written against `obduck::link::Link`, so the whole stack can be exercised on a laptop
// with no radio, no board, and no car. docs/12-system-overview.md section 3 lists it
// alongside link_espnow and link_usb for exactly this reason.
//
// Delivery is explicit. Nothing arrives until pump() is called, so a test controls when
// frames cross the wire and assertions are never racing a background task.
//
// FAULTS. The protocol bench (rollout/PROTOCOL-BENCH.md) injects loss, duplication,
// corruption and reordering on two boards; every one of those has to be reproducible on the
// host first, or a failure seen on the bench has nowhere to be debugged. So the network can
// apply the same four faults, decided by a seeded generator: the same seed and the same
// sequence of sends give the same faults on every run and on every platform. Rates are
// integer parts per million rather than floats, so no platform's rounding moves a threshold.
//
// Each fault draws from its own stream, and every stream is drawn for every opportunity
// whether or not its fault is enabled. Turning duplication on therefore does not move which
// frames are lost: a test can add one fault to a scenario and see only that fault change.
//
// SEND COMPLETION. Each frame a link sends stays in flight until pump() carries it, lost or
// delivered, as ESP-NOW reports every frame once it has left. A test can withhold those
// reports from one link, as a driver whose send callback never comes.

#include "obduck/link/link.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace obduck {
namespace link_loopback {

// How many frames the shared medium holds before send() reports QUEUE_FULL. A real link has
// a bounded driver queue; pretending otherwise would hide backpressure bugs on the host.
constexpr std::size_t LOOPBACK_QUEUE_CAPACITY = 32;

// One million parts: a rate of FAULT_PPM_ALWAYS applies the fault to every opportunity.
constexpr uint32_t FAULT_PPM_ALWAYS = 1000000;

// The faults the medium applies. All zero is a perfect medium, which is the default.
//
// Where each one applies, and why:
//
//   reorder    per frame, on the medium: a frame chosen for reordering swaps places with the
//              frame queued after it, so every receiver sees the same order, as on one radio
//              channel.
//   loss       per delivery: each receiver of a broadcast is lost independently, as each
//              radio receiver is.
//   corrupt    per delivery: one byte of that receiver's copy is XORed with a nonzero mask.
//              Other receivers of the same broadcast get the original bytes.
//   duplicate  per delivery: that receiver is handed the same frame twice in a row.
struct FaultConfig {
    uint64_t seed = 1;
    uint32_t loss_ppm = 0;
    uint32_t duplicate_ppm = 0;
    uint32_t corrupt_ppm = 0;
    uint32_t reorder_ppm = 0;
};

struct FaultCounters {
    // Deliveries dropped.
    std::size_t lost = 0;
    // Extra deliveries made: a duplicated delivery counts once here and twice in pump().
    std::size_t duplicated = 0;
    // Deliveries handed over with one byte changed.
    std::size_t corrupted = 0;
    // Frames that swapped places with their successor.
    std::size_t reordered = 0;
};

// A small deterministic generator. Not std::mt19937 with a std:: distribution: the standard
// fixes the engine but not the distributions, so the same seed could give a different fault
// pattern on another standard library, and a host failure would not reproduce elsewhere.
class FaultStream {
public:
    explicit FaultStream(uint64_t seed = 0) : state_(seed) {
    }

    // splitmix64.
    uint64_t next();

    // True with probability rate_ppm / 1e6. Always draws exactly once.
    bool roll(uint32_t rate_ppm);

    // A value in [0, bound). Always draws exactly once; bound 0 returns 0.
    uint64_t below(uint64_t bound);

private:
    uint64_t state_ = 0;
};

class LoopbackNetwork;

class LoopbackLink final : public link::Link {
public:
    LoopbackLink(LoopbackNetwork& owning_network, const link::Address& assigned_address);
    ~LoopbackLink() override;

    const link::Address& local_address() const override;

    link::Status send(const link::Address& destination, const uint8_t* payload,
                      std::size_t length) override;

    void set_receive_handler(link::ReceiveHandler handler, void* context) override;

    uint32_t frames_in_flight() const override {
        return in_flight;
    }

    void forget_frame_in_flight() override;

    // True: pump() no longer reports this link's frames as sent, as a driver whose send
    // callback never comes. Frames are still carried.
    void withhold_send_completion(bool withhold) {
        withhold_completion = withhold;
    }

    // Hands a frame to this endpoint's receive handler. Called by LoopbackNetwork::pump();
    // tests drive the network, not this.
    void accept(const link::Frame& frame);

    // One of this link's frames has left. Called by LoopbackNetwork::pump().
    void complete_send();

private:
    LoopbackNetwork& network;
    link::Address address = {};
    link::ReceiveHandler receive_handler = nullptr;
    void* receive_context = nullptr;
    uint32_t in_flight = 0;
    bool withhold_completion = false;
};

class LoopbackNetwork {
public:
    LoopbackNetwork();
    ~LoopbackNetwork() = default;

    LoopbackNetwork(const LoopbackNetwork& other) = delete;
    LoopbackNetwork& operator=(const LoopbackNetwork& other) = delete;

    void attach(LoopbackLink& endpoint);
    void detach(const LoopbackLink& endpoint);

    bool has_endpoint(const link::Address& address) const;

    // Accepts one frame into the shared medium. Nothing is delivered yet. `sender`, when
    // given, is told when pump() carries it.
    link::Status enqueue(const link::Frame& frame, LoopbackLink* sender = nullptr);

    // Delivers every frame queued at the moment of the call and returns the number of
    // endpoint deliveries performed - a broadcast to three peers counts as three, and a
    // duplicated delivery counts as two. A frame sent from inside a receive handler lands in
    // the next pump(), never this one, so a handler cannot make pump() loop forever.
    std::size_t pump();

    std::size_t pending_count() const;
    std::size_t delivered_count() const;
    std::size_t undeliverable_count() const;
    void reset_counters();

    // Installs a fault configuration and restarts every fault stream from its seed, so a
    // test that sets the same configuration twice sees the same faults twice. Clears the
    // fault counters.
    void set_faults(const FaultConfig& config);

    // Back to a perfect medium. Clears the fault counters.
    void clear_faults();

    const FaultConfig& faults() const {
        return fault_config;
    }

    const FaultCounters& fault_counters() const {
        return counters;
    }

private:
    struct Queued {
        link::Frame frame;
        LoopbackLink* sender = nullptr;
    };

    std::vector<LoopbackLink*> endpoints;
    std::deque<Queued> queue;
    // The frames pump() is carrying, so a link detached from inside a receive handler is not
    // told about a frame after it is gone.
    std::deque<Queued>* carrying = nullptr;
    std::size_t delivered = 0;
    std::size_t undeliverable = 0;

    FaultConfig fault_config;
    FaultCounters counters;
    FaultStream reorder_stream;
    FaultStream loss_stream;
    FaultStream corrupt_stream;
    FaultStream duplicate_stream;
};

}  // namespace link_loopback
}  // namespace obduck
