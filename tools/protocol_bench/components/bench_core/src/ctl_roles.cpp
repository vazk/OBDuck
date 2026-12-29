#include "obduck/bench/ctl_roles.hpp"

#include "obduck/bench/bench.hpp"
#include "obduck/bench/vector_corpus.hpp"
#include "obduck/crypto/crypto.hpp"

#include <cstring>

namespace obduck {
namespace bench {

namespace {

constexpr uint32_t PPM = 1000000;

// What `ctl lmk bad` installs: the edge's LMK with every bit flipped, so it can never equal
// the right one and is still sixteen bytes ESP-NOW accepts.
constexpr uint8_t WRONG_LMK_MASK = 0xFF;

}  // namespace

// ---------------------------------------------------------------------------------------
// CtlLossSource
// ---------------------------------------------------------------------------------------

CtlLossSource::CtlLossSource(radio_runner::FrameSource& inner, uint64_t seed)
    : inner_(inner), state_(seed) {
}

void CtlLossSource::set_drop_ppm(uint32_t ppm) {
    drop_ppm_ = ppm > PPM ? PPM : ppm;
}

uint64_t CtlLossSource::next() {
    // splitmix64, as link_loopback's fault streams use: the same seed gives the same draws on
    // every platform, which std::'s distributions do not promise.
    state_ = state_ + 0x9E3779B97F4A7C15ull;
    uint64_t mixed = state_;
    mixed = (mixed ^ (mixed >> 30)) * 0xBF58476D1CE4E5B9ull;
    mixed = (mixed ^ (mixed >> 27)) * 0x94D049BB133111EBull;
    return mixed ^ (mixed >> 31);
}

bool CtlLossSource::take(link::Received& out) {
    // The lanes are bounded, so this loop is too.
    while (inner_.take(out)) {
        if (drop_ppm_ == 0 ||
            radio_session::lane_for(out.frame.payload.data(), out.frame.length) !=
                radio_session::LANE_CTL) {
            return true;
        }
        if (next() % PPM >= drop_ppm_) {
            return true;
        }
        dropped_ = dropped_ + 1;
    }
    return false;
}

// ---------------------------------------------------------------------------------------
// BenchStatus
// ---------------------------------------------------------------------------------------

void BenchStatus::fill_status(obduck_ctl_StatusReport& report) {
    report.project_id.size = sizeof(corpus::IDENTITY_PROJECT_ID);
    std::memcpy(report.project_id.bytes, corpus::IDENTITY_PROJECT_ID,
                sizeof(corpus::IDENTITY_PROJECT_ID));
    report.hub_device_id.size = sizeof(corpus::IDENTITY_HUB_DEVICE_ID);
    std::memcpy(report.hub_device_id.bytes, corpus::IDENTITY_HUB_DEVICE_ID,
                sizeof(corpus::IDENTITY_HUB_DEVICE_ID));
    report.project_revision = corpus::IDENTITY_PROJECT_REVISION;
    report.state_revision = state_revision_;
    report.can_mode = obduck_ctl_CanMode_CAN_MODE_LISTEN_ONLY;
    report.streaming = streaming_;
    report.dictionary_sha256.size = sizeof(corpus::IDENTITY_DICTIONARY_SHA256);
    std::memcpy(report.dictionary_sha256.bytes, corpus::IDENTITY_DICTIONARY_SHA256,
                sizeof(corpus::IDENTITY_DICTIONARY_SHA256));
    report.uptime_us = uptime_us_;
}

// ---------------------------------------------------------------------------------------
// MacLearner
// ---------------------------------------------------------------------------------------

void MacLearner::heard(const radio_session::RxMeta& meta) {
    mac_ = meta.source_mac;
    heard_ = true;
}

void MacLearner::on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) {
    if (meta.header.src == peer_address_ && body.header().topic_id == TOPIC_HELLO) {
        heard(meta);
    }
}

void MacLearner::on_project_beacon(const radio_session::RxMeta& meta) {
    if (meta.header.src == peer_address_) {
        heard(meta);
    }
}

bool MacLearner::take(link::Address& mac_out) {
    if (!heard_) {
        return false;
    }
    heard_ = false;
    mac_out = mac_;
    return true;
}

// ---------------------------------------------------------------------------------------
// PeerKeys
// ---------------------------------------------------------------------------------------

PeerKeys::PeerKeys(radio_session::RadioSession& session, NativeRadio& native,
                   uint8_t peer_address, const pair_keys::DeviceId& peer_device_id,
                   const pair_keys::PairRoot& pair_root)
    : session_(session),
      native_(native),
      peer_address_(peer_address),
      peer_device_id_(peer_device_id),
      pair_root_(pair_root) {
}

bool PeerKeys::installed() const {
    return session_.find_peer(peer_address_) != nullptr;
}

radio_runner::InstallStatus PeerKeys::learn(const link::Address& mac, uint64_t now_us) {
    const radio_session::Peer* current = session_.find_peer(peer_address_);
    if (current != nullptr && current->mac == mac) {
        return radio_runner::InstallStatus::OK;
    }
    if (current != nullptr) {
        // Another board answers at this address now: the old peer goes from both tables, and
        // from the transport.
        radio_runner::remove_peer(session_, native_, peer_address_, transport_, now_us);
        native_present_ = false;
    }
    const radio_runner::InstallStatus status = radio_runner::install_peer(
        session_, native_, peer_address_, mac, peer_device_id_, pair_root_);
    if (status == radio_runner::InstallStatus::OK) {
        mac_ = mac;
        native_present_ = true;
        lmk_good_ = true;
    }
    return status;
}

bool PeerKeys::add_native(bool good_lmk) {
    const radio_session::Peer* peer = session_.find_peer(peer_address_);
    if (peer == nullptr) {
        return false;
    }
    uint8_t lmk[sizeof(peer->lmk)] = {};
    std::memcpy(lmk, peer->lmk.data(), sizeof(lmk));
    if (!good_lmk) {
        for (uint8_t& byte : lmk) {
            byte = static_cast<uint8_t>(byte ^ WRONG_LMK_MASK);
        }
    }
    // NativePeers::add_native_peer() replaces any peer already at that MAC.
    const bool added = native_.add_native_peer(peer->mac, lmk);
    crypto::secure_zero(lmk, sizeof(lmk));
    return added;
}

bool PeerKeys::set_lmk(bool good) {
    if (!add_native(good)) {
        return false;
    }
    native_present_ = true;
    lmk_good_ = good;
    return true;
}

bool PeerKeys::set_pmk(bool good) {
    if (!native_.set_standard_pmk(good)) {
        return false;
    }
    pmk_good_ = good;
    // The PMK protects an LMK as it is installed, so the native peer goes in again under the
    // one now in force. With no native peer there is nothing to re-add.
    if (!native_present_) {
        return true;
    }
    return add_native(lmk_good_);
}

bool PeerKeys::unpeer() {
    const radio_session::Peer* peer = session_.find_peer(peer_address_);
    if (peer == nullptr) {
        return false;
    }
    native_.remove_native_peer(peer->mac);
    native_present_ = false;
    return true;
}

KeysLabel PeerKeys::label() const {
    if (!native_present_) {
        return installed() ? KeysLabel::UNPEER : KeysLabel::GOOD;
    }
    if (!lmk_good_) {
        return KeysLabel::LMK_BAD;
    }
    if (!pmk_good_) {
        return KeysLabel::PMK_BAD;
    }
    return KeysLabel::GOOD;
}

}  // namespace bench
}  // namespace obduck
