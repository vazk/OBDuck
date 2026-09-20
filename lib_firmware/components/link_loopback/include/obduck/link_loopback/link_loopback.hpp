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

#include "obduck/link/link.hpp"

#include <cstddef>
#include <deque>
#include <vector>

namespace obduck {
namespace link_loopback {

// How many frames the shared medium holds before send() reports QUEUE_FULL. A real link has
// a bounded driver queue; pretending otherwise would hide backpressure bugs on the host.
constexpr std::size_t LOOPBACK_QUEUE_CAPACITY = 32;

class LoopbackNetwork;

class LoopbackLink final : public link::Link {
public:
    LoopbackLink(LoopbackNetwork& owning_network, const link::Address& assigned_address);
    ~LoopbackLink() override;

    const link::Address& local_address() const override;

    link::Status send(const link::Address& destination, const uint8_t* payload,
                      std::size_t length) override;

    void set_receive_handler(link::ReceiveHandler handler, void* context) override;

    // Hands a frame to this endpoint's receive handler. Called by LoopbackNetwork::pump();
    // tests drive the network, not this.
    void accept(const link::Frame& frame);

private:
    LoopbackNetwork& network;
    link::Address address = {};
    link::ReceiveHandler receive_handler = nullptr;
    void* receive_context = nullptr;
};

class LoopbackNetwork {
public:
    LoopbackNetwork() = default;
    ~LoopbackNetwork() = default;

    LoopbackNetwork(const LoopbackNetwork& other) = delete;
    LoopbackNetwork& operator=(const LoopbackNetwork& other) = delete;

    void attach(LoopbackLink& endpoint);
    void detach(const LoopbackLink& endpoint);

    bool has_endpoint(const link::Address& address) const;

    // Accepts one frame into the shared medium. Nothing is delivered yet.
    link::Status enqueue(const link::Frame& frame);

    // Delivers every frame queued at the moment of the call and returns the number of
    // endpoint deliveries performed - a broadcast to three peers counts as three. A frame
    // sent from inside a receive handler lands in the next pump(), never this one, so a
    // handler cannot make pump() loop forever.
    std::size_t pump();

    std::size_t pending_count() const;
    std::size_t delivered_count() const;
    std::size_t undeliverable_count() const;
    void reset_counters();

private:
    std::vector<LoopbackLink*> endpoints;
    std::deque<link::Frame> queue;
    std::size_t delivered = 0;
    std::size_t undeliverable = 0;
};

}  // namespace link_loopback
}  // namespace obduck
