#pragma once

// The link layer: the lowest firmware abstraction, and the only one that knows which
// physical transport is carrying bytes.
//
// PROJECT.md invariant 9 - "nothing above the `link` layer knows which link it's running
// on" - is the reason this header exists. Everything above it (secure/AEAD, transport,
// manager, logger) is written against `Link` and is therefore testable on a laptop against
// `link_loopback`. See docs/12-system-overview.md section 3.
//
// A link carries opaque bytes. It does not know about planes, epochs, nonces, slots, AEAD,
// or protobuf. Anything that parses a payload belongs above this layer.

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace link {

// Largest payload any link implementation must be able to carry in a single frame.
// ESP-NOW's v1 vendor-specific element caps the payload at 250 bytes, and that is the
// tightest link in the system, so it sets the value for every link.
constexpr std::size_t LINK_MAX_PAYLOAD_BYTES = 250;

// Link addresses are 6 bytes because ESP-NOW addresses are Wi-Fi MACs. A logical address
// (docs/11-addressing-and-roles.md) is a different thing and lives above this layer.
constexpr std::size_t LINK_ADDRESS_BYTES = 6;

using Address = std::array<uint8_t, LINK_ADDRESS_BYTES>;

constexpr Address ADDRESS_BROADCAST = {{0xff, 0xff, 0xff, 0xff, 0xff, 0xff}};

enum class Status : uint8_t {
    OK = 0,
    NOT_STARTED = 1,
    PAYLOAD_TOO_LARGE = 2,
    QUEUE_FULL = 3,
    UNKNOWN_PEER = 4,
    INVALID_ARGUMENT = 5
};

// Stable, human-readable name for a status. Used by test output and logging; never parsed.
const char* status_name(Status status);

bool is_broadcast(const Address& address);

// One link frame. Fixed storage: no allocation, so the same type is usable from an
// ESP-NOW receive callback and from a host test.
struct Frame {
    Address source = {};
    Address destination = {};
    std::size_t length = 0;
    std::array<uint8_t, LINK_MAX_PAYLOAD_BYTES> payload = {};
};

// Receive callback. A raw function pointer plus an opaque context, not std::function,
// because std::function may allocate and a link callback runs in a driver task.
using ReceiveHandler = void (*)(void* context, const Frame& frame);

class Link {
public:
    Link() = default;
    virtual ~Link() = default;

    Link(const Link& other) = delete;
    Link& operator=(const Link& other) = delete;

    // The address this link answers to.
    virtual const Address& local_address() const = 0;

    // Queue one payload for delivery. Returns OK when the frame was accepted by the link,
    // which is not a delivery guarantee: `rt` is lossy by design (invariant 3) and no link
    // implementation retransmits on its own.
    virtual Status send(const Address& destination, const uint8_t* payload, std::size_t length) = 0;

    // Install the receive callback. Passing nullptr detaches the current handler.
    virtual void set_receive_handler(ReceiveHandler handler, void* context) = 0;

    // SEND COMPLETION. A driver that reports when each frame has left, as ESP-NOW's send
    // callback does, lets the layer above keep one frame in flight and send the next only
    // after that report, as ESP-IDF advises (D-109). This is how many frames send() accepted
    // that the driver has not reported yet. A link whose driver reports nothing returns 0,
    // and is never busy.
    virtual uint32_t frames_in_flight() const {
        return 0;
    }

    // Forgets one frame in flight whose report never came, so a lost callback cannot hold the
    // link forever. The caller decides how long it waited. A report that arrives after all is
    // absorbed: the count never goes below zero.
    virtual void forget_frame_in_flight() {
    }

    virtual std::size_t max_payload_bytes() const {
        return LINK_MAX_PAYLOAD_BYTES;
    }
};

}  // namespace link
}  // namespace obduck
