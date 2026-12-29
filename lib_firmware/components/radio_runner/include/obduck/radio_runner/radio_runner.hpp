#pragma once

// The radio runner: the one task that owns the radio, and the one order it keeps.
//
// rollout/execution/01-ctl-transport.md section 1.4. On every cycle:
//
//   1. received frames, taken from the link's lanes (D-080), into RadioSession::receive(). A
//      ctl frame among them goes to the transport, which queues its answer and sends nothing;
//   2. RT, when the device publishes and RT is due, then CtlTransport::on_rt_sent();
//   3. CtlTransport::poll(), the only place a ctl frame is sent, and only when the link has no
//      frame in flight (D-109).
//
// So RT is checked, and sent when due, before any ctl leaves on that cycle (invariant 4). RT
// goes whatever the link has in flight; ctl waits for the link's report of its last frame, so
// RT waits behind one ctl frame at most. A device wakes the runner on that report. At
// most MAX_FRAMES_PER_CYCLE received frames are handled per cycle, so a flood of received
// frames delays RT by a bounded amount; the rest wait in their lanes for the next cycle.
//
// It knows nothing about ESP-NOW (invariant 9). The frame source, the publisher and the native
// peer table are interfaces a device implements over link_espnow and rt_publisher, and a host
// test implements over vectors and stubs.
//
// It also holds install_peer(): the radio session and the link's native ESP-NOW peer table
// updated together, so that a refusal at either leaves both as they were.

#include "obduck/ctl_transport/ctl_transport.hpp"
#include "obduck/link/lane_queues.hpp"
#include "obduck/radio_session/radio_session.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace radio_runner {

constexpr std::size_t MAX_FRAMES_PER_CYCLE = 8;

// Where received frames come from: a device link's lanes, or a test's list.
class FrameSource {
public:
    FrameSource() = default;
    virtual ~FrameSource() = default;

    FrameSource(const FrameSource& other) = delete;
    FrameSource& operator=(const FrameSource& other) = delete;

    // The next received frame, or false when none waits.
    virtual bool take(link::Received& out) = 0;
};

// The device's RT duty, when it has one: the Hub's publisher.
class Publisher {
public:
    Publisher() = default;
    virtual ~Publisher() = default;

    Publisher(const Publisher& other) = delete;
    Publisher& operator=(const Publisher& other) = delete;

    // Sends whatever RT and beacons are due at `now_us`. True when an RT frame left.
    virtual bool publish_due(uint64_t now_us) = 0;
};

struct RunnerCounters {
    uint32_t cycles = 0;
    uint32_t frames = 0;
    uint32_t rt_sent = 0;
    // Cycles that reached MAX_FRAMES_PER_CYCLE with frames still waiting.
    uint32_t cycles_cut_short = 0;
};

class RadioRunner : private radio_session::Receiver {
public:
    // Installs itself as the session's receiver; set_receiver() names where everything but
    // ctl goes.
    RadioRunner(radio_session::RadioSession& session, FrameSource& source);
    ~RadioRunner() override;

    void set_transport(ctl_transport::CtlTransport* transport) {
        transport_ = transport;
    }

    void set_publisher(Publisher* publisher) {
        publisher_ = publisher;
    }

    // The device's own receiver, for RT, beacons, refusals, and ctl when there is no
    // transport.
    void set_receiver(radio_session::Receiver* receiver) {
        receiver_ = receiver;
    }

    // One cycle, in the order above.
    void run_once(uint64_t now_us);

    // Valid only inside an upcall: when the frame being handled arrived, and its RSSI.
    int64_t current_arrival_us() const {
        return current_.arrival_us;
    }

    int32_t current_rssi() const {
        return current_.rssi;
    }

    const RunnerCounters& counters() const {
        return counters_;
    }

private:
    void on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) override;
    void on_project_beacon(const radio_session::RxMeta& meta,
                           const beacon::ProjectBeacon& body) override;
    void on_status_beacon(const radio_session::RxMeta& meta,
                          const beacon::StatusBeacon& body) override;
    void on_ctl(const radio_session::RxMeta& meta, const radio_session::Peer& peer,
                const uint8_t* body, std::size_t length) override;
    void on_reject(const radio_session::RejectInfo& info) override;

    radio_session::RadioSession& session_;
    FrameSource& source_;
    ctl_transport::CtlTransport* transport_ = nullptr;
    Publisher* publisher_ = nullptr;
    radio_session::Receiver* receiver_ = nullptr;
    uint64_t now_us_ = 0;
    link::Received current_;
    RunnerCounters counters_;
};

// The link's native ESP-NOW peer table, as install_peer() needs it.
class NativePeers {
public:
    NativePeers() = default;
    virtual ~NativePeers() = default;

    NativePeers(const NativePeers& other) = delete;
    NativePeers& operator=(const NativePeers& other) = delete;

    // Installs the native peer with its 16-byte LMK, replacing one at that MAC. False when the
    // link refuses.
    virtual bool add_native_peer(const link::Address& mac, const uint8_t* lmk) = 0;
    virtual void remove_native_peer(const link::Address& mac) = 0;
};

enum class InstallStatus : uint8_t {
    OK = 0,
    // The session refused; `session_status_out` says why. Nothing is installed anywhere.
    REFUSED_BY_SESSION = 1,
    // The link refused the native peer. Nothing is installed anywhere.
    REFUSED_BY_LINK = 2
};

const char* install_status_name(InstallStatus status);

// Derives the peer, installs the native peer with its LMK, then commits the session's peer.
// A refusal at any step leaves the session's table and the native one as they were: a native
// peer already installed is removed again if the session refuses at the end.
InstallStatus install_peer(radio_session::RadioSession& session, NativePeers& native,
                           uint8_t logical_address, const link::Address& mac,
                           const pair_keys::DeviceId& device_id,
                           const pair_keys::PairRoot& pair_root,
                           radio_session::PeerStatus* session_status_out = nullptr);

// Removes the peer from the session and the native table, and frees the transport's state
// for it (CtlTransport::forget_peer()), so a peer that leaves the roster, or is replaced at its
// address, leaves nothing behind. `transport` is nullptr on a device with none. False when
// the session has no such peer.
bool remove_peer(radio_session::RadioSession& session, NativePeers& native,
                 uint8_t logical_address, ctl_transport::CtlTransport* transport,
                 uint64_t now_us);

}  // namespace radio_runner
}  // namespace obduck
