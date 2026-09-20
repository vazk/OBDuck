#include "obduck/link_loopback/link_loopback.hpp"

#include <algorithm>
#include <cstring>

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

    return network.enqueue(frame);
}

void LoopbackLink::set_receive_handler(link::ReceiveHandler handler, void* context) {
    receive_handler = handler;
    receive_context = context;
}

void LoopbackLink::accept(const link::Frame& frame) {
    if (receive_handler == nullptr) {
        return;
    }

    receive_handler(receive_context, frame);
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
}

bool LoopbackNetwork::has_endpoint(const link::Address& address) const {
    for (const LoopbackLink* endpoint : endpoints) {
        if (endpoint->local_address() == address) {
            return true;
        }
    }

    return false;
}

link::Status LoopbackNetwork::enqueue(const link::Frame& frame) {
    if (queue.size() >= LOOPBACK_QUEUE_CAPACITY) {
        return link::Status::QUEUE_FULL;
    }

    queue.push_back(frame);
    return link::Status::OK;
}

std::size_t LoopbackNetwork::pump() {
    std::deque<link::Frame> in_flight;
    in_flight.swap(queue);

    std::size_t delivery_count = 0;

    for (const link::Frame& frame : in_flight) {
        bool delivered_to_anyone = false;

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

            endpoint->accept(frame);
            delivery_count = delivery_count + 1;
            delivered_to_anyone = true;
        }

        if (delivered_to_anyone) {
            delivered = delivered + 1;
        } else {
            undeliverable = undeliverable + 1;
        }
    }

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

}  // namespace link_loopback
}  // namespace obduck
