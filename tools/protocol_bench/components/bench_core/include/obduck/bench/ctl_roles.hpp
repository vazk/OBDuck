#pragma once

// What the bench's two ctl roles need besides the driver, in a form the host can test: the
// receive-side loss `ctl drop` applies, role A's answer to GetStatus, and the pairwise peer with
// the native keys the `ctl lmk`, `ctl pmk` and `ctl unpeer` commands change
// (rollout/execution/01-ctl-transport.md section 1.6).
//
// The firmware supplies the frame source over EspNowLink::take() and the native radio over
// EspNowLink's peer table and PMK; everything they decide is here.

#include "obduck/bench/records.hpp"
#include "obduck/ctl_dispatch/dispatcher.hpp"
#include "obduck/ctl_transport/ctl_transport.hpp"
#include "obduck/link/lane_queues.hpp"
#include "obduck/link/link.hpp"
#include "obduck/pair_keys/pair_keys.hpp"
#include "obduck/radio_runner/radio_runner.hpp"
#include "obduck/radio_session/radio_session.hpp"

#include "control.pb.h"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bench {

// `ctl drop <ppm>`: loses that share of received ctl frames before the session sees them, so
// the loss is on the receive side and the transport's retransmission is what recovers it. A
// frame is ctl when radio_session::lane_for() files it in the ctl lane, which reads only the
// cleartext plane; RT and beacons always pass. The draws come from a seeded generator, so a
// run's pattern of loss repeats for the same sequence of frames.
class CtlLossSource final : public radio_runner::FrameSource {
public:
    CtlLossSource(radio_runner::FrameSource& inner, uint64_t seed);

    void set_drop_ppm(uint32_t ppm);

    uint32_t drop_ppm() const {
        return drop_ppm_;
    }

    // ctl frames lost on purpose since start.
    uint32_t dropped() const {
        return dropped_;
    }

    bool take(link::Received& out) override;

private:
    uint64_t next();

    radio_runner::FrameSource& inner_;
    uint64_t state_ = 0;
    uint32_t drop_ppm_ = 0;
    uint32_t dropped_ = 0;
};

// Role A's StatusProvider: the corpus identity the ProjectBeacon carries, and the bench state
// role A's StatusBeacon reports, so GetStatus and the beacons agree. The firmware sets the
// state when it changes; only a real local change, a `stream on|off`, moves state_revision.
class BenchStatus final : public ctl_dispatch::StatusProvider {
public:
    BenchStatus() = default;

    void set_streaming(bool streaming) {
        streaming_ = streaming;
    }

    void set_state_revision(uint32_t state_revision) {
        state_revision_ = state_revision;
    }

    void set_uptime_us(uint64_t uptime_us) {
        uptime_us_ = uptime_us;
    }

    bool streaming() const {
        return streaming_;
    }

    uint32_t state_revision() const {
        return state_revision_;
    }

    void fill_status(obduck_ctl_StatusReport& report) override;

private:
    bool streaming_ = false;
    uint32_t state_revision_ = 0;
    uint64_t uptime_us_ = 0;
};

// Which received frames give the other board's MAC: for role A, role B's hello (build_hello());
// for role B, role A's ProjectBeacon. Each is authenticated under the broadcast key before a
// receiver sees it, and the MAC is the link-level source, never a body field (D-046). The
// runner's task takes what was heard after each cycle and hands it to PeerKeys::learn(), so
// the peer table never changes inside a receive upcall.
class MacLearner {
public:
    explicit MacLearner(uint8_t peer_address) : peer_address_(peer_address) {
    }

    // From the receiver's on_rt(): a hello from the peer's logical address.
    void on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body);

    // From the receiver's on_project_beacon(): a beacon from the peer's logical address.
    void on_project_beacon(const radio_session::RxMeta& meta);

    // The MAC heard most recently, once per hearing. False when nothing new was heard.
    bool take(link::Address& mac_out);

private:
    void heard(const radio_session::RxMeta& meta);

    uint8_t peer_address_ = 0;
    bool heard_ = false;
    link::Address mac_ = {};
};

// The native radio under a pairwise peer: ESP-NOW's peer table, and the PMK native LMK
// encryption uses. The firmware implements it over EspNowLink; a host test over a table.
class NativeRadio : public radio_runner::NativePeers {
public:
    // The standard PMK, link_espnow::ESPNOW_PMK (D-076), or for `ctl pmk bad` a value no
    // product uses. False when the radio refuses.
    virtual bool set_standard_pmk(bool standard) = 0;
};

// The other board as this board's pairwise peer, keyed from the corpus' public pair root.
//
// THE MAC IS LEARNED. Role B learns role A's from the source of A's ProjectBeacon, and role A
// learns B's from the source of B's hello (build_hello()), both authenticated under the
// broadcast key. The first MAC installs the peer through radio_runner::install_peer(), so the
// session and the native table change together or not at all; the same MAC again changes
// nothing; a different one, a board swapped, replaces the peer, and the old one's transport
// state goes with it (radio_runner::remove_peer()). Installing derives the keys, which
// allocates inside mbedTLS, so it happens once, near boot, not in steady state.
//
// THE KEY COMMANDS change only the native peer and never derive anything:
//
//   set_lmk(good)   re-adds the native peer with its own LMK, or with that LMK's bits flipped;
//   set_pmk(good)   sets ESP-NOW's PMK, then re-adds the native peer so its LMK is installed
//                   under the PMK now in force (D-079: what a mismatch does is observed);
//   unpeer()        removes the native peer and keeps the session's.
//
// label() is what every ctl record carries: unpeer, then lmk_bad, then pmk_bad, then good,
// the first that holds.
class PeerKeys {
public:
    PeerKeys(radio_session::RadioSession& session, NativeRadio& native, uint8_t peer_address,
             const pair_keys::DeviceId& peer_device_id, const pair_keys::PairRoot& pair_root);

    PeerKeys(const PeerKeys& other) = delete;
    PeerKeys& operator=(const PeerKeys& other) = delete;

    // The board's ctl transport, whose state for a replaced peer is freed. nullptr: none.
    void set_transport(ctl_transport::CtlTransport* transport) {
        transport_ = transport;
    }

    radio_runner::InstallStatus learn(const link::Address& mac, uint64_t now_us);

    bool installed() const;

    const link::Address& mac() const {
        return mac_;
    }

    uint8_t peer_address() const {
        return peer_address_;
    }

    // False when no peer is installed or the radio refuses; the label then stays as it was.
    bool set_lmk(bool good);
    // False when the radio refuses the PMK, or no peer is installed to re-add under it.
    bool set_pmk(bool good);
    bool unpeer();

    KeysLabel label() const;

private:
    bool add_native(bool good_lmk);

    radio_session::RadioSession& session_;
    NativeRadio& native_;
    ctl_transport::CtlTransport* transport_ = nullptr;
    uint8_t peer_address_ = 0;
    pair_keys::DeviceId peer_device_id_ = {};
    pair_keys::PairRoot pair_root_ = {};
    link::Address mac_ = {};
    bool native_present_ = false;
    bool lmk_good_ = true;
    bool pmk_good_ = true;
};

}  // namespace bench
}  // namespace obduck
