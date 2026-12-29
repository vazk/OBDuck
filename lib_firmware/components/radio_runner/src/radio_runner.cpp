#include "obduck/radio_runner/radio_runner.hpp"

#include "obduck/crypto/crypto.hpp"

namespace obduck {
namespace radio_runner {

RadioRunner::RadioRunner(radio_session::RadioSession& session, FrameSource& source)
    : session_(session), source_(source) {
    session_.set_receiver(this);
}

RadioRunner::~RadioRunner() {
    session_.set_receiver(nullptr);
}

void RadioRunner::run_once(uint64_t now_us) {
    now_us_ = now_us;
    counters_.cycles = counters_.cycles + 1;

    // 1. Received frames. Nothing sends here: the transport only queues.
    std::size_t handled = 0;
    while (handled < MAX_FRAMES_PER_CYCLE && source_.take(current_)) {
        session_.receive(current_.frame);
        handled = handled + 1;
    }
    counters_.frames = counters_.frames + static_cast<uint32_t>(handled);
    if (handled == MAX_FRAMES_PER_CYCLE) {
        counters_.cycles_cut_short = counters_.cycles_cut_short + 1;
    }
    current_ = link::Received();

    // 2. RT, before any ctl leaves.
    if (publisher_ != nullptr && publisher_->publish_due(now_us)) {
        counters_.rt_sent = counters_.rt_sent + 1;
        if (transport_ != nullptr) {
            transport_->on_rt_sent(now_us);
        }
    }

    // 3. ctl, within the budget.
    if (transport_ != nullptr) {
        transport_->poll(now_us);
    }
}

void RadioRunner::on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) {
    if (receiver_ != nullptr) {
        receiver_->on_rt(meta, body);
    }
}

void RadioRunner::on_project_beacon(const radio_session::RxMeta& meta,
                                    const beacon::ProjectBeacon& body) {
    if (receiver_ != nullptr) {
        receiver_->on_project_beacon(meta, body);
    }
}

void RadioRunner::on_status_beacon(const radio_session::RxMeta& meta,
                                   const beacon::StatusBeacon& body) {
    if (receiver_ != nullptr) {
        receiver_->on_status_beacon(meta, body);
    }
}

void RadioRunner::on_ctl(const radio_session::RxMeta& meta, const radio_session::Peer& peer,
                         const uint8_t* body, std::size_t length) {
    // The runner's clock, not the frame's arrival time: the transport's timers only move
    // forward (D-080).
    if (transport_ != nullptr) {
        transport_->on_frame(meta, peer, body, length, now_us_);
    } else if (receiver_ != nullptr) {
        receiver_->on_ctl(meta, peer, body, length);
    }
}

void RadioRunner::on_reject(const radio_session::RejectInfo& info) {
    if (receiver_ != nullptr) {
        receiver_->on_reject(info);
    }
}

const char* install_status_name(InstallStatus status) {
    switch (status) {
        case InstallStatus::OK:
            return "OK";
        case InstallStatus::REFUSED_BY_SESSION:
            return "REFUSED_BY_SESSION";
        case InstallStatus::REFUSED_BY_LINK:
            return "REFUSED_BY_LINK";
    }
    return "UNKNOWN";
}

InstallStatus install_peer(radio_session::RadioSession& session, NativePeers& native,
                           uint8_t logical_address, const link::Address& mac,
                           const pair_keys::DeviceId& device_id,
                           const pair_keys::PairRoot& pair_root,
                           radio_session::PeerStatus* session_status_out) {
    radio_session::Peer derived;
    radio_session::PeerStatus status =
        session.derive_peer(logical_address, mac, device_id, pair_root, derived);
    InstallStatus result = InstallStatus::OK;
    if (status != radio_session::PeerStatus::OK) {
        result = InstallStatus::REFUSED_BY_SESSION;
    } else if (!native.add_native_peer(mac, derived.lmk.data())) {
        result = InstallStatus::REFUSED_BY_LINK;
    } else {
        status = session.install_peer(derived);
        if (status != radio_session::PeerStatus::OK) {
            native.remove_native_peer(mac);
            result = InstallStatus::REFUSED_BY_SESSION;
        }
    }
    crypto::secure_zero(&derived, sizeof(derived));
    if (session_status_out != nullptr) {
        *session_status_out = status;
    }
    return result;
}

bool remove_peer(radio_session::RadioSession& session, NativePeers& native,
                 uint8_t logical_address, ctl_transport::CtlTransport* transport,
                 uint64_t now_us) {
    const radio_session::Peer* peer = session.find_peer(logical_address);
    if (peer == nullptr) {
        return false;
    }
    const link::Address mac = peer->mac;
    // The transport first, while the peer is still the session's: its streams end and their
    // handlers run before the keys go.
    if (transport != nullptr) {
        transport->forget_peer(logical_address, now_us);
    }
    session.remove_peer(logical_address);
    native.remove_native_peer(mac);
    return true;
}

}  // namespace radio_runner
}  // namespace obduck
