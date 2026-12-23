#include "obduck/radio_session/radio_session.hpp"

#include <cstring>

namespace obduck {
namespace radio_session {

const link::LaneSpec RECEIVE_LANES[RECEIVE_LANE_COUNT] = {
    {4, link::WhenFull::DROP_OLDEST},
    {16, link::WhenFull::REFUSE_NEWEST},
    {4, link::WhenFull::DROP_OLDEST},
};

int lane_for(const uint8_t* payload, std::size_t length) {
    if (payload == nullptr || length <= wire::OFFSET_PLANE ||
        payload[wire::OFFSET_MAGIC] != wire::NET_MAGIC) {
        return -1;
    }
    switch (payload[wire::OFFSET_PLANE]) {
        case static_cast<uint8_t>(wire::Plane::RT):
            return LANE_RT;
        case static_cast<uint8_t>(wire::Plane::CTL):
            return LANE_CTL;
        case static_cast<uint8_t>(wire::Plane::BEACON):
            return LANE_BEACON;
        default:
            return -1;
    }
}

const char* reject_reason_name(RejectReason reason) {
    switch (reason) {
        case RejectReason::OVERSIZED:
            return "OVERSIZED";
        case RejectReason::MALFORMED:
            return "MALFORMED";
        case RejectReason::NOT_OURS:
            return "NOT_OURS";
        case RejectReason::INCOMPATIBLE_MAJOR:
            return "INCOMPATIBLE_MAJOR";
        case RejectReason::UNKNOWN_PLANE:
            return "UNKNOWN_PLANE";
        case RejectReason::NOT_ADDRESSED:
            return "NOT_ADDRESSED";
        case RejectReason::UNKNOWN_SENDER:
            return "UNKNOWN_SENDER";
        case RejectReason::BAD_TAG:
            return "BAD_TAG";
        case RejectReason::FOREIGN_PROJECT:
            return "FOREIGN_PROJECT";
        case RejectReason::STALE_EPOCH:
            return "STALE_EPOCH";
        case RejectReason::REPLAY:
            return "REPLAY";
    }
    return "UNKNOWN";
}

const char* send_status_name(SendStatus status) {
    switch (status) {
        case SendStatus::OK:
            return "OK";
        case SendStatus::NOT_CONFIGURED:
            return "NOT_CONFIGURED";
        case SendStatus::ENCODE_FAILED:
            return "ENCODE_FAILED";
        case SendStatus::SEQUENCER_REFUSED:
            return "SEQUENCER_REFUSED";
        case SendStatus::PROTECT_FAILED:
            return "PROTECT_FAILED";
        case SendStatus::LINK_REFUSED:
            return "LINK_REFUSED";
        case SendStatus::UNKNOWN_PEER:
            return "UNKNOWN_PEER";
        case SendStatus::INVALID_ARGUMENT:
            return "INVALID_ARGUMENT";
    }
    return "UNKNOWN";
}

const char* peer_status_name(PeerStatus status) {
    switch (status) {
        case PeerStatus::OK:
            return "OK";
        case PeerStatus::NOT_CONFIGURED:
            return "NOT_CONFIGURED";
        case PeerStatus::INVALID_ADDRESS:
            return "INVALID_ADDRESS";
        case PeerStatus::DUPLICATE:
            return "DUPLICATE";
        case PeerStatus::TABLE_FULL:
            return "TABLE_FULL";
        case PeerStatus::DERIVATION_FAILED:
            return "DERIVATION_FAILED";
    }
    return "UNKNOWN";
}

void Receiver::on_rt(const RxMeta& meta, const wire::RtReader& body) {
    (void)meta;
    (void)body;
}

void Receiver::on_project_beacon(const RxMeta& meta, const beacon::ProjectBeacon& body) {
    (void)meta;
    (void)body;
}

void Receiver::on_status_beacon(const RxMeta& meta, const beacon::StatusBeacon& body) {
    (void)meta;
    (void)body;
}

void Receiver::on_ctl(const RxMeta& meta, const Peer& peer, const uint8_t* body,
                      std::size_t length) {
    (void)meta;
    (void)peer;
    (void)body;
    (void)length;
}

void Receiver::on_reject(const RejectInfo& info) {
    (void)info;
}

uint32_t Counters::rejected_total() const {
    uint32_t total = 0;
    for (std::size_t index = 0; index < REJECT_REASON_COUNT; index = index + 1) {
        total = total + rejected[index];
    }
    return total;
}

RadioSession::RadioSession(link::Link& link, wire::NonceSequencer& sequencer)
    : link_(link), sequencer_(sequencer) {
}

RadioSession::~RadioSession() {
    link_.set_receive_handler(nullptr, nullptr);
    crypto::secure_zero(config_.broadcast_key.data(), config_.broadcast_key.size());
    crypto::secure_zero(foreign_key_.data(), foreign_key_.size());
    for (Peer& peer : peers_) {
        crypto::secure_zero(&peer, sizeof(peer));
    }
}

bool RadioSession::configure(const SessionConfig& config) {
    if (config.own_address == wire::ADDRESS_BROADCAST ||
        config.own_address == wire::ADDRESS_INVALID) {
        return false;
    }

    config_ = config;
    for (Peer& peer : peers_) {
        crypto::secure_zero(&peer, sizeof(peer));
        peer = Peer();
    }
    group_replay_.reset();
    pairwise_replay_.reset();
    counters_ = Counters();
    configured_ = true;

    link_.set_receive_handler(&RadioSession::on_link_frame, this);
    return true;
}

PeerStatus RadioSession::add_peer(uint8_t logical_address, const link::Address& mac,
                                  const pair_keys::DeviceId& peer_device_id,
                                  const pair_keys::PairRoot& pair_root) {
    Peer derived;
    PeerStatus status = derive_peer(logical_address, mac, peer_device_id, pair_root, derived);
    if (status == PeerStatus::OK) {
        status = install_peer(derived);
    }
    crypto::secure_zero(&derived, sizeof(derived));
    return status;
}

PeerStatus RadioSession::derive_peer(uint8_t logical_address, const link::Address& mac,
                                     const pair_keys::DeviceId& peer_device_id,
                                     const pair_keys::PairRoot& pair_root, Peer& peer_out) const {
    if (!configured_) {
        return PeerStatus::NOT_CONFIGURED;
    }
    if (logical_address == wire::ADDRESS_BROADCAST || logical_address == wire::ADDRESS_INVALID ||
        logical_address == config_.own_address) {
        return PeerStatus::INVALID_ADDRESS;
    }
    if (find_peer(logical_address) != nullptr) {
        return PeerStatus::DUPLICATE;
    }
    bool room = false;
    for (const Peer& candidate : peers_) {
        room = room || !candidate.in_use;
    }
    if (!room) {
        return PeerStatus::TABLE_FULL;
    }

    // Every key this edge will ever use is derived here, once. mbedTLS's HKDF allocates, so
    // this is configuration and never runs on the per-frame path.
    pair_keys::PairContext context;
    Peer derived;
    bool ok = context.begin(config_.project_id, config_.own_device_id, peer_device_id,
                            pair_root) == pair_keys::DeriveStatus::OK;
    if (ok) {
        pair_keys::CtlKey tx = {};
        pair_keys::CtlKey rx = {};
        ok = pair_keys::derive_ctl_key(context, config_.own_device_id, peer_device_id, tx) ==
                 pair_keys::DeriveStatus::OK &&
             pair_keys::derive_ctl_key(context, peer_device_id, config_.own_device_id, rx) ==
                 pair_keys::DeriveStatus::OK &&
             pair_keys::derive_espnow_lmk(context, derived.lmk) == pair_keys::DeriveStatus::OK;
        std::memcpy(derived.tx_key.data(), tx.data(), derived.tx_key.size());
        std::memcpy(derived.rx_key.data(), rx.data(), derived.rx_key.size());
        crypto::secure_zero(tx.data(), tx.size());
        crypto::secure_zero(rx.data(), rx.size());
    }
    context.wipe();

    if (!ok) {
        crypto::secure_zero(&derived, sizeof(derived));
        return PeerStatus::DERIVATION_FAILED;
    }

    derived.in_use = true;
    derived.logical_address = logical_address;
    derived.mac = mac;
    derived.device_id = peer_device_id;
    peer_out = derived;
    crypto::secure_zero(&derived, sizeof(derived));
    return PeerStatus::OK;
}

PeerStatus RadioSession::install_peer(const Peer& peer) {
    if (!configured_) {
        return PeerStatus::NOT_CONFIGURED;
    }
    if (!peer.in_use || peer.logical_address == wire::ADDRESS_BROADCAST ||
        peer.logical_address == wire::ADDRESS_INVALID ||
        peer.logical_address == config_.own_address) {
        return PeerStatus::INVALID_ADDRESS;
    }
    if (find_peer(peer.logical_address) != nullptr) {
        return PeerStatus::DUPLICATE;
    }
    Peer* slot = nullptr;
    for (Peer& candidate : peers_) {
        if (!candidate.in_use) {
            slot = &candidate;
            break;
        }
    }
    if (slot == nullptr) {
        return PeerStatus::TABLE_FULL;
    }
    *slot = peer;
    // A new edge starts with no replay history: nothing it sent before now was authentic to
    // this device.
    pairwise_replay_.reset(peer.logical_address);
    return PeerStatus::OK;
}

bool RadioSession::remove_peer(uint8_t logical_address) {
    for (Peer& candidate : peers_) {
        if (candidate.in_use && candidate.logical_address == logical_address) {
            crypto::secure_zero(&candidate, sizeof(candidate));
            candidate = Peer();
            pairwise_replay_.reset(logical_address);
            return true;
        }
    }
    return false;
}

const Peer* RadioSession::find_peer(uint8_t logical_address) const {
    for (const Peer& peer : peers_) {
        if (peer.in_use && peer.logical_address == logical_address) {
            return &peer;
        }
    }
    return nullptr;
}

void RadioSession::set_diagnostic_foreign_key(const crypto::AeadKey& key) {
    foreign_key_ = key;
    has_foreign_key_ = true;
}

void RadioSession::clear_diagnostic_foreign_key() {
    crypto::secure_zero(foreign_key_.data(), foreign_key_.size());
    has_foreign_key_ = false;
}

uint32_t RadioSession::now_cycles() const {
    return (clock_ != nullptr) ? clock_() : 0;
}

SendStatus RadioSession::send_protected(uint8_t plane, uint8_t dst,
                                        const link::Address& link_destination,
                                        const crypto::AeadKey& key, std::size_t body_length,
                                        uint32_t encode_cycles) {
    const uint32_t protect_start = now_cycles();

    wire::NetHeader header;
    header.dst = dst;
    header.src = config_.own_address;
    header.plane = plane;

    // The nonce is the last thing taken before sealing, and once taken it is spent whatever
    // happens next: a counter is never issued twice, even for a frame that never left.
    last_sequencer_status_ = sequencer_.next_into(header);
    if (last_sequencer_status_ != wire::SequencerStatus::OK) {
        return SendStatus::SEQUENCER_REFUSED;
    }

    std::size_t frame_length = 0;
    const wire::ProtectStatus protect_status =
        wire::protect_frame(key, header, tx_body_, body_length, tx_frame_, sizeof(tx_frame_),
                            frame_length);
    if (protect_status != wire::ProtectStatus::OK) {
        counters_.send_failures = counters_.send_failures + 1;
        return SendStatus::PROTECT_FAILED;
    }

    const uint32_t link_start = now_cycles();
    last_link_status_ = link_.send(link_destination, tx_frame_, frame_length);
    const uint32_t link_end = now_cycles();
    last_frame_bytes_ = frame_length;

    if (last_link_status_ != link::Status::OK) {
        counters_.send_failures = counters_.send_failures + 1;
        return SendStatus::LINK_REFUSED;
    }

    last_tx_timing_.encode_cycles = encode_cycles;
    last_tx_timing_.protect_cycles = link_start - protect_start;
    last_tx_timing_.link_cycles = link_end - link_start;
    return SendStatus::OK;
}

SendStatus RadioSession::send_rt(const wire::RtBodyHeader& header, const wire::RtGroup* groups,
                                 std::size_t group_count) {
    if (!configured_) {
        return SendStatus::NOT_CONFIGURED;
    }

    const uint32_t encode_start = now_cycles();
    std::size_t body_length = 0;
    if (wire::encode_rt_body(header, groups, group_count, tx_body_, sizeof(tx_body_),
                             body_length) != wire::RtEncodeStatus::OK) {
        // Refused before a nonce is taken: an unencodable body costs no counter.
        return SendStatus::ENCODE_FAILED;
    }
    const uint32_t encode_cycles = now_cycles() - encode_start;

    const SendStatus status =
        send_protected(static_cast<uint8_t>(wire::Plane::RT), wire::ADDRESS_BROADCAST,
                       link::ADDRESS_BROADCAST, config_.broadcast_key, body_length, encode_cycles);
    if (status == SendStatus::OK) {
        counters_.sent_rt = counters_.sent_rt + 1;
    }
    return status;
}

SendStatus RadioSession::send_rt_body(const uint8_t* body, std::size_t length) {
    if (!configured_) {
        return SendStatus::NOT_CONFIGURED;
    }
    if ((body == nullptr && length > 0) || length > sizeof(tx_body_)) {
        return SendStatus::ENCODE_FAILED;
    }

    std::memcpy(tx_body_, body, length);
    const SendStatus status =
        send_protected(static_cast<uint8_t>(wire::Plane::RT), wire::ADDRESS_BROADCAST,
                       link::ADDRESS_BROADCAST, config_.broadcast_key, length, 0);
    if (status == SendStatus::OK) {
        counters_.sent_rt = counters_.sent_rt + 1;
    }
    return status;
}

SendStatus RadioSession::send_project_beacon(const beacon::ProjectBeacon& body) {
    if (!configured_) {
        return SendStatus::NOT_CONFIGURED;
    }

    std::size_t body_length = 0;
    if (!beacon::encode_project_beacon(body, tx_body_, sizeof(tx_body_), body_length)) {
        return SendStatus::ENCODE_FAILED;
    }

    const SendStatus status =
        send_protected(static_cast<uint8_t>(wire::Plane::BEACON), wire::ADDRESS_BROADCAST,
                       link::ADDRESS_BROADCAST, config_.broadcast_key, body_length, 0);
    if (status == SendStatus::OK) {
        counters_.sent_beacons = counters_.sent_beacons + 1;
    }
    return status;
}

SendStatus RadioSession::send_status_beacon(const beacon::StatusBeacon& body) {
    if (!configured_) {
        return SendStatus::NOT_CONFIGURED;
    }

    std::size_t body_length = 0;
    if (!beacon::encode_status_beacon(body, tx_body_, sizeof(tx_body_), body_length)) {
        return SendStatus::ENCODE_FAILED;
    }

    const SendStatus status =
        send_protected(static_cast<uint8_t>(wire::Plane::BEACON), wire::ADDRESS_BROADCAST,
                       link::ADDRESS_BROADCAST, config_.broadcast_key, body_length, 0);
    if (status == SendStatus::OK) {
        counters_.sent_beacons = counters_.sent_beacons + 1;
    }
    return status;
}

SendStatus RadioSession::send_ctl_frame(uint8_t peer_address, const uint8_t* body,
                                        std::size_t length) {
    if (!configured_) {
        return SendStatus::NOT_CONFIGURED;
    }
    if ((body == nullptr && length > 0) || length > sizeof(tx_body_)) {
        return SendStatus::INVALID_ARGUMENT;
    }

    const Peer* peer = find_peer(peer_address);
    if (peer == nullptr) {
        // Refused before a nonce is taken.
        return SendStatus::UNKNOWN_PEER;
    }

    std::memcpy(tx_body_, body, length);
    const SendStatus status = send_protected(static_cast<uint8_t>(wire::Plane::CTL),
                                             peer_address, peer->mac, peer->tx_key, length, 0);
    if (status == SendStatus::OK) {
        counters_.sent_ctl = counters_.sent_ctl + 1;
    }
    return status;
}

void RadioSession::on_link_frame(void* context, const link::Frame& frame) {
    static_cast<RadioSession*>(context)->receive(frame);
}

void RadioSession::reject(RejectReason reason, const link::Frame& frame, bool header_parsed,
                          const wire::NetHeader& header) {
    const std::size_t index = static_cast<std::size_t>(reason);
    counters_.rejected[index] = counters_.rejected[index] + 1;

    if (receiver_ == nullptr) {
        return;
    }
    RejectInfo info;
    info.reason = reason;
    info.source_mac = frame.source;
    info.header_parsed = header_parsed;
    info.header = header;
    info.frame_bytes = frame.length;
    receiver_->on_reject(info);
}

void RadioSession::receive(const link::Frame& frame) {
    counters_.link_frames = counters_.link_frames + 1;

    // configure() is what installs the link handler, so only a direct call can get here
    // unconfigured. With no key there is nothing to check a frame against.
    if (!configured_) {
        return;
    }

    wire::NetHeader header;

    // 1. Bounds, the version gate, and the header. Nothing here costs a decryption.
    if (frame.length > wire::MAX_FRAME_BYTES) {
        reject(RejectReason::OVERSIZED, frame, false, header);
        return;
    }
    switch (wire::parse_net_header(frame.payload.data(), frame.length, header)) {
        case wire::HeaderStatus::OK:
            break;
        case wire::HeaderStatus::TOO_SHORT:
            reject(RejectReason::MALFORMED, frame, false, header);
            return;
        case wire::HeaderStatus::NOT_OURS:
            reject(RejectReason::NOT_OURS, frame, false, header);
            return;
        case wire::HeaderStatus::INCOMPATIBLE_MAJOR:
            reject(RejectReason::INCOMPATIBLE_MAJOR, frame, false, header);
            return;
    }
    if (frame.length < wire::MIN_FRAME_BYTES) {
        reject(RejectReason::MALFORMED, frame, true, header);
        return;
    }

    // 2. The key, by plane and source.
    const crypto::AeadKey* key = nullptr;
    const Peer* peer = nullptr;
    wire::ReplayTable* replay = nullptr;
    switch (header.plane) {
        case static_cast<uint8_t>(wire::Plane::RT):
        case static_cast<uint8_t>(wire::Plane::BEACON):
            if (header.dst != wire::ADDRESS_BROADCAST) {
                reject(RejectReason::NOT_ADDRESSED, frame, true, header);
                return;
            }
            key = &config_.broadcast_key;
            replay = &group_replay_;
            break;
        case static_cast<uint8_t>(wire::Plane::CTL):
            if (header.dst != config_.own_address) {
                reject(RejectReason::NOT_ADDRESSED, frame, true, header);
                return;
            }
            peer = find_peer(header.src);
            if (peer == nullptr) {
                reject(RejectReason::UNKNOWN_SENDER, frame, true, header);
                return;
            }
            key = &peer->rx_key;
            replay = &pairwise_replay_;
            break;
        default:
            reject(RejectReason::UNKNOWN_PLANE, frame, true, header);
            return;
    }

    // 3. Authenticate. Nothing after the header is read before this succeeds.
    RxMeta meta;
    meta.source_mac = frame.source;
    meta.header = header;
    meta.frame_bytes = frame.length;

    const uint32_t open_start = now_cycles();
    std::size_t plaintext_length = 0;
    wire::NetHeader opened_header;
    const wire::OpenStatus open_status =
        wire::open_frame(*key, frame.payload.data(), frame.length, opened_header, rx_plaintext_,
                         sizeof(rx_plaintext_), plaintext_length);
    meta.open_cycles = now_cycles() - open_start;

    if (open_status != wire::OpenStatus::OK) {
        if (open_status == wire::OpenStatus::AUTH_FAILED) {
            // A bench may hold another project's key, to tell its frames from noise. The
            // frame is refused either way.
            if (has_foreign_key_ && peer == nullptr) {
                std::size_t foreign_length = 0;
                wire::NetHeader foreign_header;
                if (wire::open_frame(foreign_key_, frame.payload.data(), frame.length,
                                     foreign_header, rx_plaintext_, sizeof(rx_plaintext_),
                                     foreign_length) == wire::OpenStatus::OK) {
                    crypto::secure_zero(rx_plaintext_, foreign_length);
                    reject(RejectReason::FOREIGN_PROJECT, frame, true, header);
                    return;
                }
            }
            reject(RejectReason::BAD_TAG, frame, true, header);
        } else if (open_status == wire::OpenStatus::FRAME_TOO_LARGE) {
            reject(RejectReason::OVERSIZED, frame, true, header);
        } else {
            reject(RejectReason::MALFORMED, frame, true, header);
        }
        return;
    }

    // 4. Replay. Recorded now, after authentication, so only an authentic frame moves a
    //    window - and before the body is read, so an authentic frame is consumed once
    //    whether or not its body turns out to decode.
    switch (replay->check_and_update(header.src, header.epoch, header.counter)) {
        case wire::ReplayVerdict::ACCEPT:
            break;
        case wire::ReplayVerdict::REJECT_STALE_EPOCH:
            reject(RejectReason::STALE_EPOCH, frame, true, header);
            return;
        case wire::ReplayVerdict::REJECT_DUPLICATE:
        case wire::ReplayVerdict::REJECT_BELOW_WINDOW:
            reject(RejectReason::REPLAY, frame, true, header);
            return;
    }

    // 5. The body.
    const uint32_t decode_start = now_cycles();
    switch (header.plane) {
        case static_cast<uint8_t>(wire::Plane::RT): {
            wire::RtReader reader;
            if (reader.parse(rx_plaintext_, plaintext_length) != wire::RtDecodeStatus::OK) {
                reject(RejectReason::MALFORMED, frame, true, header);
                return;
            }
            meta.decode_cycles = now_cycles() - decode_start;
            counters_.accepted_rt = counters_.accepted_rt + 1;
            if (receiver_ != nullptr) {
                receiver_->on_rt(meta, reader);
            }
            return;
        }
        case static_cast<uint8_t>(wire::Plane::BEACON): {
            const uint8_t kind = beacon::beacon_kind(rx_plaintext_, plaintext_length);
            if (kind == beacon::KIND_PROJECT_BEACON) {
                beacon::ProjectBeacon body;
                if (beacon::decode_project_beacon(rx_plaintext_, plaintext_length, body) !=
                    beacon::DecodeStatus::OK) {
                    reject(RejectReason::MALFORMED, frame, true, header);
                    return;
                }
                // "After authentication it requires exact project ... IDs." The rest of the
                // expectation - Hub ID, revision, dictionary - is the receiver's to judge.
                if (body.project_id != config_.project_id) {
                    reject(RejectReason::FOREIGN_PROJECT, frame, true, header);
                    return;
                }
                meta.decode_cycles = now_cycles() - decode_start;
                counters_.accepted_project_beacons = counters_.accepted_project_beacons + 1;
                if (receiver_ != nullptr) {
                    receiver_->on_project_beacon(meta, body);
                }
                return;
            }
            if (kind == beacon::KIND_STATUS_BEACON) {
                beacon::StatusBeacon body;
                if (beacon::decode_status_beacon(rx_plaintext_, plaintext_length, body) !=
                    beacon::DecodeStatus::OK) {
                    reject(RejectReason::MALFORMED, frame, true, header);
                    return;
                }
                meta.decode_cycles = now_cycles() - decode_start;
                counters_.accepted_status_beacons = counters_.accepted_status_beacons + 1;
                if (receiver_ != nullptr) {
                    receiver_->on_status_beacon(meta, body);
                }
                return;
            }
            if (plaintext_length == 0) {
                reject(RejectReason::MALFORMED, frame, true, header);
                return;
            }
            // docs/14: unknown kinds are ignored after successful authentication.
            counters_.ignored_beacon_kinds = counters_.ignored_beacon_kinds + 1;
            return;
        }
        default: {
            meta.decode_cycles = now_cycles() - decode_start;
            counters_.accepted_ctl = counters_.accepted_ctl + 1;
            if (receiver_ != nullptr) {
                receiver_->on_ctl(meta, *peer, rx_plaintext_, plaintext_length);
            }
            return;
        }
    }
}

void RadioSession::reset_counters() {
    counters_ = Counters();
}

void RadioSession::reset_replay() {
    group_replay_.reset();
    pairwise_replay_.reset();
}

}  // namespace radio_session
}  // namespace obduck
