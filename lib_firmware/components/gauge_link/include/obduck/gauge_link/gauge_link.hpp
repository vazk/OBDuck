#pragma once

// The Gauge's side of the radio (MVP-PLAN.md step 5): what it reads from its bundle, and how it
// comes to trust a Hub.
//
// WHAT THE BUNDLE GIVES (radio_config_from_bundle()). The channel, the project, its own stable
// ID and logical address (D-084), the broadcast key, the Hub's stable ID and the pair root the
// Gauge shares with it, and the dictionary, parsed here and not yet bound. Everything is copied:
// a later commit decodes into the same storage. No MAC: the Hub's comes from its beacon.
//
// HOW A HUB IS TRUSTED (HubJoin), docs/14 § ProjectBeacon:
//
//   1. rt_receiver judged a ProjectBeacon CANDIDATE_HUB and offers its link-level source MAC.
//   2. beacon::HubPeerBinding decides: no verified Hub yet, so install it as a candidate. The
//      Hub becomes the session's peer at 0x01 with its derived directional keys, and the
//      link's native peer with its derived LMK, together through radio_runner::install_peer().
//      A verified Hub is never evicted by a candidate.
//   3. A pairwise GetStatus goes to the candidate over ctl. Only a StatusReport that opened
//      under the A/C pair key, and names the provisioned project and Hub, proves the candidate,
//      and only then is the binding confirmed. A refusal, a timeout or another identity leaves
//      the candidate unproved, and GetStatus is asked again after GET_STATUS_RETRY_US.
//
// RT does not wait for any of this: the dictionary binds on the beacon (rt_receiver), and RT is
// group-authenticated whatever the pairwise state. The pairwise proof is what ctl relies on.
//
// ONE TASK. Every method runs on the radio runner's task, between cycles: on_candidate() and
// poll() after RadioRunner::run_once(). The GetStatus completion runs inside the transport,
// also on that task. Installing a peer derives keys, which allocates inside mbedTLS: it happens
// once per candidate, which is configuration, never per frame.

#include "obduck/beacon/beacon.hpp"
#include "obduck/boot_identity/boot_identity.hpp"
#include "obduck/ctl_dispatch/client.hpp"
#include "obduck/ctl_transport/ctl_transport.hpp"
#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/link/link.hpp"
#include "obduck/pair_keys/pair_keys.hpp"
#include "obduck/provisioning/bundle.hpp"
#include "obduck/radio_runner/radio_runner.hpp"
#include "obduck/radio_session/radio_session.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace gauge_link {

// docs/11-addressing-and-roles.md: the Hub is 0x01.
constexpr uint8_t HUB_ADDRESS = 0x01;

// A GetStatus that did not prove the candidate is asked again after this long.
constexpr uint64_t GET_STATUS_RETRY_US = 1000000;

enum class ConfigStatus : uint8_t {
    OK = 0,
    // The bundle is not a Gauge's: the product stack validated it for this role, so this is a
    // wiring fault.
    NOT_A_GAUGE = 1,
    // The dictionary does not parse. Invariant 1: nothing is decoded.
    DICTIONARY_REFUSED = 2
};

const char* config_status_name(ConfigStatus status);

struct RadioConfig {
    uint8_t channel = 0;
    uint32_t project_revision = 0;
    // own_address is the Gauge's logical address from its bundle (D-084).
    radio_session::SessionConfig session;
    pair_keys::DeviceId hub_device_id = {};
    pair_keys::PairRoot hub_pair_root = {};
    // What the Hub's ProjectBeacon must carry, for rt_receiver.
    beacon::ProjectExpectation expectation;
    gauge_ui::ParseStatus parse_status = gauge_ui::ParseStatus::INVALID_ARGUMENT;
};

// Copies a validated Gauge bundle into `out` and parses its dictionary into `dictionary`,
// unbound. Wipe `out` when done with it: it holds the pair root and the broadcast key.
ConfigStatus radio_config_from_bundle(const provisioning::Bundle& bundle,
                                      gauge_ui::SignalDictionary& dictionary, RadioConfig& out);

enum class JoinState : uint8_t {
    // No candidate Hub heard yet.
    LISTENING = 0,
    // A candidate is installed; its GetStatus is open or will be asked.
    PROVING = 1,
    // A StatusReport under the pair key named the provisioned Hub: the binding is committed.
    VERIFIED = 2
};

const char* join_state_name(JoinState state);

struct JoinCounters {
    uint32_t candidates = 0;
    uint32_t installs = 0;
    uint32_t install_refusals = 0;
    // A candidate MAC heard while another is verified: remembered, not installed.
    uint32_t kept_verified = 0;
    uint32_t get_status_sent = 0;
    uint32_t get_status_refused_to_open = 0;
    // The stream closed with anything but COMPLETE.
    uint32_t get_status_failed = 0;
    // Answered, but not with a StatusReport naming the provisioned project and Hub.
    uint32_t proofs_refused = 0;
    uint32_t proofs = 0;
};

// What the proving GetStatus said, for the Gauge's own status line.
struct HubStatus {
    bool known = false;
    boot_identity::BootNonce boot_nonce = {};
    uint32_t project_revision = 0;
    uint32_t state_revision = 0;
    bool streaming = false;
};

class HubJoin {
public:
    // `config` is copied. The session must already be configured with config.session.
    HubJoin(radio_session::RadioSession& session, radio_runner::NativePeers& native,
            ctl_transport::CtlTransport& transport, ctl_dispatch::CtlClient& client,
            const RadioConfig& config);
    ~HubJoin();

    HubJoin(const HubJoin& other) = delete;
    HubJoin& operator=(const HubJoin& other) = delete;

    // A CANDIDATE_HUB beacon's source MAC, from rt_receiver::HubReceiver::take_candidate().
    void on_candidate(const link::Address& mac, uint64_t now_us);

    // Opens the proving GetStatus when one is due. Sends nothing itself: the transport's poll()
    // does, on the runner's next cycle.
    void poll(uint64_t now_us);

    JoinState state() const {
        return state_;
    }

    const beacon::HubPeerBinding& binding() const {
        return binding_;
    }

    const JoinCounters& counters() const {
        return counters_;
    }

    const HubStatus& hub_status() const {
        return hub_status_;
    }

    radio_runner::InstallStatus last_install() const {
        return last_install_;
    }

private:
    static void on_status_answer(void* context, const ctl_transport::Completion& completion);
    void answered(const ctl_transport::Completion& completion);
    bool proves_the_hub(const obduck_ctl_StatusReport& report) const;

    radio_session::RadioSession& session_;
    radio_runner::NativePeers& native_;
    ctl_transport::CtlTransport& transport_;
    ctl_dispatch::CtlClient& client_;
    RadioConfig config_;

    beacon::HubPeerBinding binding_;
    JoinState state_ = JoinState::LISTENING;
    link::Address installed_mac_ = {};
    bool installed_ = false;
    bool request_open_ = false;
    uint16_t stream_id_ = 0;
    uint64_t last_now_us_ = 0;
    uint32_t request_id_ = 0;
    uint64_t next_ask_us_ = 0;
    radio_runner::InstallStatus last_install_ = radio_runner::InstallStatus::OK;
    JoinCounters counters_;
    HubStatus hub_status_;
    uint8_t request_[ctl_transport::MAX_MESSAGE_BYTES] = {};
};

}  // namespace gauge_link
}  // namespace obduck
