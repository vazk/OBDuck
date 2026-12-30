#pragma once

// The Hub's radio, in the parts that are not ESP-NOW (MVP-PLAN.md step 5): its roster as
// pairwise peers, and its answer to a Gauge's ctl GetStatus.
//
// THE ROSTER (Roster). Each Gauge in the active bundle becomes a pairwise peer: the session's
// peer at the Gauge's logical address (D-084), keyed by the pair root the two share, and the
// link's native peer at the Gauge's factory MAC with the derived LMK, together through
// radio_runner::install_peer(). The roster is copied out of the bundle at boot, because a later
// commit decodes into the same storage; installing derives keys, which allocates inside mbedTLS,
// so it runs once, at radio start. A Gauge the session or the link refuses is reported and
// skipped: one bad entry does not cost the others their peers.
//
// GETSTATUS (RadioStatus). ctl_dispatch answers a radio GetStatus from a StatusProvider; this
// one reports what the Hub's USB GetStatus reports (usb_protocol's fill_status_report): the
// active configuration's identity, the live state from the same StatusSource, and the state
// revision the RT publisher carries in its StatusBeacon, so the beacon and the report agree.
// The dispatcher writes the boot nonce from the CommandTarget the request was checked against.
// fill_status() runs on the radio task and reads only plain words and atomics.

#include "obduck/ctl_dispatch/dispatcher.hpp"
#include "obduck/link/link.hpp"
#include "obduck/pair_keys/pair_keys.hpp"
#include "obduck/provisioning/bundle.hpp"
#include "obduck/radio_runner/radio_runner.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/rt_publisher/rt_publisher.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/messages.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace hub_runtime {

// The Hub's roster is up to eight Gauges, as many as a bundle lists (provisioning.options). The
// session holds one peer more, for the V1 Bridge.
constexpr std::size_t MAX_ROSTER = 8;
static_assert(MAX_ROSTER < radio_session::MAX_CTL_PEERS,
              "the session holds every Gauge of a full roster and the Bridge");

struct RosterPeer {
    uint8_t logical_address = 0;
    link::Address mac = {};
    pair_keys::DeviceId device_id = {};
    pair_keys::PairRoot pair_root = {};
};

struct PeerResult {
    uint8_t logical_address = 0;
    radio_runner::InstallStatus install = radio_runner::InstallStatus::OK;
    radio_session::PeerStatus session = radio_session::PeerStatus::OK;
};

class Roster {
public:
    Roster() = default;
    ~Roster();

    Roster(const Roster& other) = delete;
    Roster& operator=(const Roster& other) = delete;

    // Copies a validated Hub bundle's roster. Entries past MAX_ROSTER are counted in
    // dropped() and not kept. Replaces anything loaded before.
    void load(const provisioning::Bundle& bundle);

    std::size_t count() const {
        return count_;
    }

    std::size_t dropped() const {
        return dropped_;
    }

    const RosterPeer& at(std::size_t index) const {
        return peers_[index];
    }

    // Installs every Gauge in the session and the link. Writes one result per loaded entry
    // into `results` when given (room for count()), and returns how many were installed.
    std::size_t install(radio_session::RadioSession& session, radio_runner::NativePeers& native,
                        PeerResult* results = nullptr) const;

    // Wipes the copied pair roots.
    void clear();

private:
    RosterPeer peers_[MAX_ROSTER];
    std::size_t count_ = 0;
    std::size_t dropped_ = 0;
};

// The active configuration's part of the report, copied at boot.
struct HubIdentity {
    usb_protocol::ProjectId project_id;
    usb_protocol::DeviceId hub_device_id;
    uint32_t project_revision = 0;
    usb_protocol::Sha256 dictionary_sha256;
    usb_protocol::VersionString fw_version;
    bool storage_fault = false;
    bool configuration_fault = false;
};

class RadioStatus : public ctl_dispatch::StatusProvider {
public:
    // `live` and `publisher` outlive this object. `live` may be null: the report then says not
    // streaming, with the boot-time faults only.
    RadioStatus(const usb_protocol::StatusSource* live, const rt_publisher::HubPublisher& publisher)
        : live_(live), publisher_(publisher) {
    }

    // Once, at boot, before the radio starts.
    void set_identity(const HubIdentity& identity) {
        identity_ = identity;
    }

    void fill_status(obduck_ctl_StatusReport& report) override;

private:
    const usb_protocol::StatusSource* live_;
    const rt_publisher::HubPublisher& publisher_;
    HubIdentity identity_;
};

// The Hub's RT duty for the radio runner: one publisher tick per runner cycle, before any ctl
// leaves on that cycle (invariant 4). A tick sends only what is due, so a cycle woken by a
// received frame sends nothing extra. True when an RT frame left.
class RtDuty : public radio_runner::Publisher {
public:
    explicit RtDuty(rt_publisher::HubPublisher& publisher) : publisher_(publisher) {
    }

    bool publish_due(uint64_t now_us) override {
        const uint32_t before = publisher_.counters().rt_frames;
        publisher_.tick(now_us);
        return publisher_.counters().rt_frames != before;
    }

private:
    rt_publisher::HubPublisher& publisher_;
};

// The identity the Hub's boot state, read from its active bundle, gives the report.
HubIdentity hub_identity_from(const usb_protocol::DeviceState& state);

}  // namespace hub_runtime
}  // namespace obduck
