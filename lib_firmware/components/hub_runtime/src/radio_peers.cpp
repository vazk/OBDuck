// The Hub's roster as pairwise peers, and its ctl GetStatus. See radio_peers.hpp.

#include "obduck/hub_runtime/radio_peers.hpp"

#include "obduck/crypto/crypto.hpp"

#include <cstring>

namespace obduck {
namespace hub_runtime {
namespace {

template <std::size_t N, typename BytesField>
void copy_field(std::array<uint8_t, N>& out, const BytesField& field) {
    out.fill(0);
    std::memcpy(out.data(), field.bytes, field.size < N ? field.size : N);
}

template <typename ReportField, typename Bounded>
void put_bytes(ReportField& field, const Bounded& value) {
    const std::size_t length =
        value.length() < sizeof(field.bytes) ? value.length() : sizeof(field.bytes);
    std::memcpy(field.bytes, value.data(), length);
    field.size = static_cast<pb_size_t>(length);
}

static_assert(sizeof(provisioning::Bundle::roster) / sizeof(obduck_provisioning_RosterEntry) <= MAX_ROSTER,
              "every Gauge a bundle may list has a peer slot in the session");

}  // namespace

Roster::~Roster() {
    clear();
}

void Roster::clear() {
    crypto::secure_zero(peers_, sizeof(peers_));
    for (RosterPeer& peer : peers_) {
        peer = RosterPeer();
    }
    count_ = 0;
    dropped_ = 0;
}

void Roster::load(const provisioning::Bundle& bundle) {
    clear();
    for (pb_size_t index = 0; index < bundle.roster_count; index = index + 1) {
        if (count_ == MAX_ROSTER) {
            dropped_ = dropped_ + 1;
            continue;
        }
        const obduck_provisioning_RosterEntry& entry = bundle.roster[index];
        RosterPeer& peer = peers_[count_];
        // validate_bundle() held it to 0x20 to 0x3F and unique in the roster (D-084).
        peer.logical_address = static_cast<uint8_t>(entry.logical_address);
        copy_field(peer.mac, entry.factory_mac);
        copy_field(peer.device_id, entry.device_id);
        copy_field(peer.pair_root, entry.pair_root);
        count_ = count_ + 1;
    }
}

std::size_t Roster::install(radio_session::RadioSession& session, radio_runner::NativePeers& native,
                            PeerResult* results) const {
    std::size_t installed = 0;
    for (std::size_t index = 0; index < count_; index = index + 1) {
        const RosterPeer& peer = peers_[index];
        radio_session::PeerStatus why = radio_session::PeerStatus::OK;
        const radio_runner::InstallStatus status = radio_runner::install_peer(
            session, native, peer.logical_address, peer.mac, peer.device_id, peer.pair_root, &why);
        if (status == radio_runner::InstallStatus::OK) {
            installed = installed + 1;
        }
        if (results != nullptr) {
            results[index].logical_address = peer.logical_address;
            results[index].install = status;
            results[index].session = why;
        }
    }
    return installed;
}

HubIdentity hub_identity_from(const usb_protocol::DeviceState& state) {
    HubIdentity identity;
    identity.project_id = state.project_id;
    identity.hub_device_id = state.device_id;
    identity.project_revision = state.project_revision;
    identity.dictionary_sha256 = state.dictionary_sha256;
    identity.fw_version = state.firmware_version;
    identity.storage_fault = state.storage_fault;
    identity.configuration_fault = state.configuration_fault;
    return identity;
}

void RadioStatus::fill_status(obduck_ctl_StatusReport& report) {
    put_bytes(report.project_id, identity_.project_id);
    put_bytes(report.hub_device_id, identity_.hub_device_id);
    report.project_revision = identity_.project_revision;
    report.state_revision = publisher_.state_revision();
    // Invariant 5: nothing on this build enters another CAN mode (fw_hub/main/hub_main.cpp).
    report.can_mode = obduck_ctl_CanMode_CAN_MODE_LISTEN_ONLY;
    report.logging = false;
    report.storage_fault = identity_.storage_fault;
    report.configuration_fault = identity_.configuration_fault;
    put_bytes(report.dictionary_sha256, identity_.dictionary_sha256);
    report.last_error = 0;
    const std::size_t version =
        identity_.fw_version.length() < sizeof(report.fw_version) - 1 ? identity_.fw_version.length()
                                                                      : sizeof(report.fw_version) - 1;
    std::memcpy(report.fw_version, identity_.fw_version.data(), version);
    report.fw_version[version] = '\0';
    if (live_ != nullptr) {
        // The same source the USB GetStatus reads, so the two say the same thing.
        const usb_protocol::LiveStatus live = live_->live_status();
        report.streaming = live.streaming;
        report.configuration_fault = identity_.configuration_fault || live.configuration_fault;
        report.uptime_us = live.uptime_us;
    }
}

}  // namespace hub_runtime
}  // namespace obduck
