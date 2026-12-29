// The Gauge's side of the radio. See gauge_link.hpp.

#include "obduck/gauge_link/gauge_link.hpp"

#include "obduck/crypto/crypto.hpp"

#include <cstring>
#include <type_traits>

namespace obduck {
namespace gauge_link {
namespace {

// The number a role arrived with, read as its storage holds it (bundle.cpp's enum_number()).
template <typename Enum>
uint32_t enum_number(const Enum& field) {
    typename std::underlying_type<Enum>::type number = 0;
    static_assert(sizeof(number) == sizeof(field), "an enum is stored as its underlying type");
    std::memcpy(&number, &field, sizeof(number));
    return static_cast<uint32_t>(number);
}

template <std::size_t N, typename BytesField>
void copy_field(std::array<uint8_t, N>& out, const BytesField& field) {
    out.fill(0);
    std::memcpy(out.data(), field.bytes, field.size < N ? field.size : N);
}

template <typename BytesField, std::size_t N>
bool field_equals(const BytesField& field, const std::array<uint8_t, N>& expected) {
    return field.size == N && std::memcmp(field.bytes, expected.data(), N) == 0;
}

}  // namespace

const char* config_status_name(ConfigStatus status) {
    switch (status) {
        case ConfigStatus::OK: return "OK";
        case ConfigStatus::NOT_A_GAUGE: return "NOT_A_GAUGE";
        case ConfigStatus::DICTIONARY_REFUSED: return "DICTIONARY_REFUSED";
    }
    return "UNKNOWN";
}

const char* join_state_name(JoinState state) {
    switch (state) {
        case JoinState::LISTENING: return "LISTENING";
        case JoinState::PROVING: return "PROVING";
        case JoinState::VERIFIED: return "VERIFIED";
    }
    return "UNKNOWN";
}

ConfigStatus radio_config_from_bundle(const provisioning::Bundle& bundle,
                                      gauge_ui::SignalDictionary& dictionary, RadioConfig& out) {
    out = RadioConfig();
    dictionary.reset();
    if (enum_number(bundle.role) != obduck_ctl_DeviceRole_DEVICE_ROLE_GAUGE) {
        return ConfigStatus::NOT_A_GAUGE;
    }
    out.channel = static_cast<uint8_t>(bundle.espnow_channel);
    out.project_revision = bundle.project_revision;
    // validate_bundle() held it to 0x20 to 0x3F (D-084).
    out.session.own_address = static_cast<uint8_t>(bundle.logical_address);
    copy_field(out.session.project_id, bundle.project_id);
    copy_field(out.session.own_device_id, bundle.device_id);
    copy_field(out.session.broadcast_key, bundle.broadcast_key);
    copy_field(out.hub_device_id, bundle.hub_device_id);
    copy_field(out.hub_pair_root, bundle.hub_pair_root);

    // Parsed here, before a commit can reuse the bundle's storage. The bytes parsed are the
    // bytes hashed, so the identity the Hub's beacon must name is this text's.
    out.parse_status = dictionary.parse(bundle.signal_dictionary.bytes, bundle.signal_dictionary.size);
    if (out.parse_status != gauge_ui::ParseStatus::OK) {
        return ConfigStatus::DICTIONARY_REFUSED;
    }

    out.expectation.project_id = out.session.project_id;
    out.expectation.hub_device_id = out.hub_device_id;
    out.expectation.project_revision = bundle.project_revision;
    std::memcpy(out.expectation.signal_dictionary_sha256.data(), dictionary.identity().data(),
                out.expectation.signal_dictionary_sha256.size());
    out.expectation.espnow_channel = out.channel;
    return ConfigStatus::OK;
}

HubJoin::HubJoin(radio_session::RadioSession& session, radio_runner::NativePeers& native,
                 ctl_transport::CtlTransport& transport, ctl_dispatch::CtlClient& client,
                 const RadioConfig& config)
    : session_(session), native_(native), transport_(transport), client_(client), config_(config) {}

HubJoin::~HubJoin() {
    if (request_open_) {
        // The completion handler names this object; it must not run after it is gone.
        transport_.cancel(HUB_ADDRESS, stream_id_, last_now_us_);
    }
    crypto::secure_zero(&config_, sizeof(config_));
}

void HubJoin::on_candidate(const link::Address& mac, uint64_t now_us) {
    last_now_us_ = now_us;
    counters_.candidates = counters_.candidates + 1;
    const beacon::PeerBindingAction action = binding_.observe_candidate(mac);
    if (action == beacon::PeerBindingAction::KEEP_VERIFIED_PEER) {
        // A pending candidate never evicts a verified Hub (docs/14). Any enrolled device holding
        // the broadcast key could have sent the beacon.
        counters_.kept_verified = counters_.kept_verified + 1;
        return;
    }
    if (action != beacon::PeerBindingAction::INSTALL_CANDIDATE) {
        return;
    }
    if (installed_ && installed_mac_ == mac) {
        // The candidate being proved, heard again.
        return;
    }
    if (installed_) {
        // Another unproved candidate replaces this one. An open GetStatus to the old MAC is
        // abandoned: its answer could prove only the MAC it went to.
        if (request_open_) {
            transport_.cancel(HUB_ADDRESS, stream_id_, now_us);
        }
        radio_runner::remove_peer(session_, native_, HUB_ADDRESS, &transport_, now_us);
        installed_ = false;
    }
    radio_session::PeerStatus why = radio_session::PeerStatus::OK;
    last_install_ = radio_runner::install_peer(session_, native_, HUB_ADDRESS, mac,
                                               config_.hub_device_id, config_.hub_pair_root, &why);
    if (last_install_ != radio_runner::InstallStatus::OK) {
        counters_.install_refusals = counters_.install_refusals + 1;
        state_ = JoinState::LISTENING;
        return;
    }
    counters_.installs = counters_.installs + 1;
    installed_ = true;
    installed_mac_ = mac;
    state_ = JoinState::PROVING;
    next_ask_us_ = now_us;
}

void HubJoin::poll(uint64_t now_us) {
    last_now_us_ = now_us;
    if (state_ != JoinState::PROVING || request_open_ || now_us < next_ask_us_) {
        return;
    }
    request_id_ = request_id_ + 1;
    if (request_id_ == 0) {
        request_id_ = 1;
    }
    boot_identity::SenderId sender = {};
    std::memcpy(sender.data(), config_.session.own_device_id.data(), sender.size());
    const std::size_t length = client_.build_get_status(sender, request_id_,
                                                        boot_identity::ZERO_BOOT_NONCE, request_,
                                                        sizeof(request_));
    // A GetStatus is a harmless read, so it is never critical (D-075).
    const ctl_transport::OpenStatus status =
        length == 0 ? ctl_transport::OpenStatus::INVALID_ARGUMENT
                    : transport_.request(HUB_ADDRESS, request_, length, false, &HubJoin::on_status_answer,
                                         this, now_us, &stream_id_);
    if (status != ctl_transport::OpenStatus::OK) {
        counters_.get_status_refused_to_open = counters_.get_status_refused_to_open + 1;
        next_ask_us_ = now_us + GET_STATUS_RETRY_US;
        return;
    }
    counters_.get_status_sent = counters_.get_status_sent + 1;
    request_open_ = true;
}

void HubJoin::on_status_answer(void* context, const ctl_transport::Completion& completion) {
    static_cast<HubJoin*>(context)->answered(completion);
}

bool HubJoin::proves_the_hub(const obduck_ctl_StatusReport& report) const {
    // The report opened under ctl(Hub, Gauge), which only the two ends hold. It must also be
    // about the Hub and the project this Gauge was provisioned for.
    return field_equals(report.hub_device_id, config_.hub_device_id) &&
           field_equals(report.project_id, config_.session.project_id);
}

void HubJoin::answered(const ctl_transport::Completion& completion) {
    request_open_ = false;
    next_ask_us_ = completion.closed_at_us + GET_STATUS_RETRY_US;
    if (completion.code != static_cast<uint16_t>(ctl_transport::CloseCode::COMPLETE)) {
        counters_.get_status_failed = counters_.get_status_failed + 1;
        return;
    }
    ctl_dispatch::CommandAnswer answer;
    const ctl_dispatch::AnswerStatus status = client_.read_get_status_answer(
        completion.response, completion.response_length, request_id_, answer);
    if (status != ctl_dispatch::AnswerStatus::OK || !answer.is_report() ||
        !proves_the_hub(answer.report) || !installed_) {
        counters_.proofs_refused = counters_.proofs_refused + 1;
        return;
    }
    binding_.confirm_with_pairwise_proof(installed_mac_);
    state_ = JoinState::VERIFIED;
    counters_.proofs = counters_.proofs + 1;
    hub_status_.known = true;
    copy_field(hub_status_.boot_nonce, answer.report.boot_nonce);
    // The Hub's boot, as the pair key proves it: how the transport tells a Hub restart from an
    // epoch that merely moved (D-109).
    if (answer.report.boot_nonce.size == hub_status_.boot_nonce.size()) {
        transport_.on_peer_boot_nonce(HUB_ADDRESS, hub_status_.boot_nonce, completion.closed_at_us,
                                      completion.stream_id);
    }
    hub_status_.project_revision = answer.report.project_revision;
    hub_status_.state_revision = answer.report.state_revision;
    hub_status_.streaming = answer.report.streaming;
}

}  // namespace gauge_link
}  // namespace obduck
