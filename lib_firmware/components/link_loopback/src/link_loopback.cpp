#include "obduck/link_loopback/link_loopback.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace obduck {
namespace link_loopback {

LoopbackLink::LoopbackLink(LoopbackNetwork& owning_network, const link::Address& assigned_address)
    : network(owning_network), address(assigned_address) {
    network.attach(*this);
}

LoopbackLink::~LoopbackLink() {
    network.detach(*this);
}

const link::Address& LoopbackLink::local_address() const {
    return address;
}

link::Status LoopbackLink::send(const link::Address& destination, const uint8_t* payload,
                                std::size_t length) {
    if (payload == nullptr || length == 0) {
        return link::Status::INVALID_ARGUMENT;
    }

    if (length > max_payload_bytes()) {
        return link::Status::PAYLOAD_TOO_LARGE;
    }

    if (!link::is_broadcast(destination) && !network.has_endpoint(destination)) {
        return link::Status::UNKNOWN_PEER;
    }

    link::Frame frame = {};
    frame.source = address;
    frame.destination = destination;
    frame.length = length;
    std::memcpy(frame.payload.data(), payload, length);

    const link::Status status = network.enqueue(frame, this);
    if (status == link::Status::OK) {
        in_flight = in_flight + 1;
    }
    return status;
}

void LoopbackLink::set_receive_handler(link::ReceiveHandler handler, void* context) {
    receive_handler = handler;
    receive_context = context;
}

void LoopbackLink::forget_frame_in_flight() {
    if (in_flight > 0) {
        in_flight = in_flight - 1;
    }
}

void LoopbackLink::complete_send() {
    if (!withhold_completion && in_flight > 0) {
        in_flight = in_flight - 1;
    }
}

void LoopbackLink::accept(const link::Frame& frame) {
    if (receive_handler == nullptr) {
        return;
    }

    receive_handler(receive_context, frame);
}

LoopbackNetwork::LoopbackNetwork() {
    set_faults(FaultConfig());
}

void LoopbackNetwork::attach(LoopbackLink& endpoint) {
    const auto existing = std::find(endpoints.begin(), endpoints.end(), &endpoint);
    if (existing != endpoints.end()) {
        return;
    }

    endpoints.push_back(&endpoint);
}

void LoopbackNetwork::detach(const LoopbackLink& endpoint) {
    const auto removed = std::remove(endpoints.begin(), endpoints.end(), &endpoint);
    endpoints.erase(removed, endpoints.end());
    // Its frames still cross; nobody is left to tell they did.
    for (Queued& queued : queue) {
        if (queued.sender == &endpoint) {
            queued.sender = nullptr;
        }
    }
    if (carrying != nullptr) {
        for (Queued& queued : *carrying) {
            if (queued.sender == &endpoint) {
                queued.sender = nullptr;
            }
        }
    }
}

bool LoopbackNetwork::has_endpoint(const link::Address& address) const {
    for (const LoopbackLink* endpoint : endpoints) {
        if (endpoint->local_address() == address) {
            return true;
        }
    }

    return false;
}

link::Status LoopbackNetwork::enqueue(const link::Frame& frame, LoopbackLink* sender) {
    if (queue.size() >= LOOPBACK_QUEUE_CAPACITY) {
        return link::Status::QUEUE_FULL;
    }

    Queued queued;
    queued.frame = frame;
    queued.sender = sender;
    queue.push_back(queued);
    return link::Status::OK;
}

std::size_t LoopbackNetwork::pump() {
    std::deque<Queued> in_flight;
    in_flight.swap(queue);
    carrying = &in_flight;

    // Reordering is a property of the medium, decided once per frame before anyone
    // receives, so every receiver sees the same order. A swapped pair is not reconsidered:
    // a frame moves at most one place per pump.
    for (std::size_t index = 0; index < in_flight.size(); index = index + 1) {
        if (!reorder_stream.roll(fault_config.reorder_ppm)) {
            continue;
        }
        if (index + 1 < in_flight.size()) {
            std::swap(in_flight[index], in_flight[index + 1]);
            counters.reordered = counters.reordered + 1;
            index = index + 1;
        }
    }

    std::size_t delivery_count = 0;

    for (Queued& queued : in_flight) {
        const link::Frame& frame = queued.frame;
        bool addressed_to_anyone = false;
        bool delivered_to_anyone = false;

        // The frame has left its sender, whether or not anyone hears it, as ESP-NOW reports a
        // unicast frame nobody acknowledged as sent too. A sender detached since is not told.
        if (queued.sender != nullptr) {
            queued.sender->complete_send();
        }

        // Copy the endpoint list: a receive handler may attach or detach an endpoint, and
        // iterating the live vector while that happens is undefined behaviour.
        const std::vector<LoopbackLink*> receivers = endpoints;

        for (LoopbackLink* endpoint : receivers) {
            if (endpoint->local_address() == frame.source) {
                continue;
            }

            const bool addressed_to_endpoint =
                link::is_broadcast(frame.destination) ||
                (endpoint->local_address() == frame.destination);

            if (!addressed_to_endpoint) {
                continue;
            }
            addressed_to_anyone = true;

            // Every stream is drawn for every delivery, enabled or not, so one fault's
            // pattern never depends on whether another fault is switched on.
            const bool lose = loss_stream.roll(fault_config.loss_ppm);
            const bool corrupt = corrupt_stream.roll(fault_config.corrupt_ppm);
            const uint64_t corrupt_position = corrupt_stream.below(frame.length);
            const uint8_t corrupt_mask = static_cast<uint8_t>(1 + corrupt_stream.below(255));
            const bool duplicate = duplicate_stream.roll(fault_config.duplicate_ppm);

            if (lose) {
                counters.lost = counters.lost + 1;
                continue;
            }

            // The corrupted copy is this receiver's only; `frame` stays as it was sent for
            // every other receiver of a broadcast.
            link::Frame copy = frame;
            if (corrupt && copy.length > 0) {
                copy.payload[corrupt_position] =
                    static_cast<uint8_t>(copy.payload[corrupt_position] ^ corrupt_mask);
                counters.corrupted = counters.corrupted + 1;
            }

            endpoint->accept(copy);
            delivery_count = delivery_count + 1;
            delivered_to_anyone = true;

            if (duplicate) {
                endpoint->accept(copy);
                delivery_count = delivery_count + 1;
                counters.duplicated = counters.duplicated + 1;
            }
        }

        if (delivered_to_anyone) {
            delivered = delivered + 1;
        } else if (!addressed_to_anyone) {
            undeliverable = undeliverable + 1;
        }
    }

    carrying = nullptr;
    return delivery_count;
}

std::size_t LoopbackNetwork::pending_count() const {
    return queue.size();
}

std::size_t LoopbackNetwork::delivered_count() const {
    return delivered;
}

std::size_t LoopbackNetwork::undeliverable_count() const {
    return undeliverable;
}

void LoopbackNetwork::reset_counters() {
    delivered = 0;
    undeliverable = 0;
}

uint64_t FaultStream::next() {
    state_ = state_ + 0x9E3779B97F4A7C15ull;
    uint64_t mixed = state_;
    mixed = (mixed ^ (mixed >> 30)) * 0xBF58476D1CE4E5B9ull;
    mixed = (mixed ^ (mixed >> 27)) * 0x94D049BB133111EBull;
    return mixed ^ (mixed >> 31);
}

bool FaultStream::roll(uint32_t rate_ppm) {
    return below(FAULT_PPM_ALWAYS) < rate_ppm;
}

uint64_t FaultStream::below(uint64_t bound) {
    const uint64_t value = next();
    return (bound == 0) ? 0 : value % bound;
}

void LoopbackNetwork::set_faults(const FaultConfig& config) {
    fault_config = config;
    counters = FaultCounters();

    // One seed, four independent streams. The constants only have to differ; they are the
    // first four 64-bit words of the fractional part of pi.
    reorder_stream = FaultStream(config.seed ^ 0x243F6A8885A308D3ull);
    loss_stream = FaultStream(config.seed ^ 0x13198A2E03707344ull);
    corrupt_stream = FaultStream(config.seed ^ 0xA4093822299F31D0ull);
    duplicate_stream = FaultStream(config.seed ^ 0x082EFA98EC4E6C89ull);
}

void LoopbackNetwork::clear_faults() {
    set_faults(FaultConfig());
}

}  // namespace link_loopback
}  // namespace obduck
