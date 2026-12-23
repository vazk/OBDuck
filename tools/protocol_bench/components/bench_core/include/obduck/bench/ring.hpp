#pragma once

// A fixed single-producer, single-consumer ring.
//
// The receive path produces a record per frame and must never block on the USB port, which
// stalls for up to 50 ms when a host is attached and not reading. So the producer pushes
// here and returns; a lower-priority task drains the ring and prints. A full ring drops the
// record and counts it, and the count is printed, so the report knows its per-frame data is
// incomplete rather than silently thinner.
//
// No allocation, no lock. One producer task and one consumer task, no more.

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bench {

template <typename Item, std::size_t Capacity>
class SpscRing {
    static_assert(Capacity >= 2 && (Capacity & (Capacity - 1)) == 0,
                  "capacity is a power of two, so the index wraps with a mask");

public:
    bool push(const Item& item) {
        const uint32_t tail = tail_.load(std::memory_order_relaxed);
        const uint32_t head = head_.load(std::memory_order_acquire);
        if (tail - head >= Capacity) {
            dropped_.store(dropped_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
            return false;
        }
        items_[tail & (Capacity - 1)] = item;
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

    bool pop(Item& item_out) {
        const uint32_t head = head_.load(std::memory_order_relaxed);
        const uint32_t tail = tail_.load(std::memory_order_acquire);
        if (head == tail) {
            return false;
        }
        item_out = items_[head & (Capacity - 1)];
        head_.store(head + 1, std::memory_order_release);
        return true;
    }

    std::size_t size() const {
        return tail_.load(std::memory_order_acquire) - head_.load(std::memory_order_acquire);
    }

    uint32_t dropped() const {
        return dropped_.load(std::memory_order_relaxed);
    }

private:
    Item items_[Capacity] = {};
    std::atomic<uint32_t> head_{0};
    std::atomic<uint32_t> tail_{0};
    std::atomic<uint32_t> dropped_{0};
};

}  // namespace bench
}  // namespace obduck
