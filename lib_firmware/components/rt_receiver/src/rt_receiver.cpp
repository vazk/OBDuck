// A receiver's view of the Hub's RT broadcast. See rt_receiver.hpp.

#include "obduck/rt_receiver/rt_receiver.hpp"

#include "obduck/gauge_ui/rt_adapter.hpp"

#include <cstring>

namespace obduck {
namespace rt_receiver {
namespace {

// An age the Hub's clock says is at least this old: one below the stale sentinel.
constexpr uint64_t AGE_SATURATED_MS = gauge_ui::AGE_MS_SATURATED;

}  // namespace

const char* binding_name(Binding binding) {
    switch (binding) {
        case Binding::WAITING_FOR_HUB: return "WAITING_FOR_HUB";
        case Binding::BOUND: return "BOUND";
        case Binding::DICTIONARY_MISMATCH: return "DICTIONARY_MISMATCH";
    }
    return "UNKNOWN";
}

HubReceiver::HubReceiver(gauge_ui::SignalDictionary& dictionary, MillisClock clock)
    : dictionary_(dictionary), clock_(clock) {
    snapshot_.set_silence_limit_ms(HUB_SILENCE_MS);
}

void HubReceiver::set_expectation(const beacon::ProjectExpectation& expectation) {
    expectation_ = expectation;
    has_expectation_ = true;
}

void HubReceiver::forget_values() {
    snapshot_.reset();
    have_frame_ = false;
    last_t_us_ = 0;
    for (uint64_t& t_us : group_t_us_) {
        t_us = 0;
    }
}

uint8_t HubReceiver::group_of(uint16_t present) const {
    for (uint8_t slot = 0; slot < gauge_ui::MAX_SLOTS_PER_TOPIC; slot = slot + 1) {
        if ((present & (1u << slot)) == 0) {
            continue;
        }
        const gauge_ui::SignalDescriptor* descriptor = dictionary_.descriptor_for_slot(slot);
        if (descriptor != nullptr && descriptor->status == gauge_ui::SignalStatus::ACTIVE) {
            return descriptor->group_index;
        }
    }
    return gauge_ui::GROUP_INVALID;
}

bool HubReceiver::take_candidate(link::Address& mac_out) {
    if (!candidate_pending_) {
        return false;
    }
    candidate_pending_ = false;
    mac_out = candidate_mac_;
    return true;
}

void HubReceiver::bind(const radio_session::RxMeta& meta, const beacon::ProjectBeacon& body) {
    if (binding_ == Binding::BOUND) {
        return;
    }
    crypto::Sha256Digest announced = {};
    std::memcpy(announced.data(), body.signal_dictionary_sha256.data(), announced.size());
    if (!dictionary_.is_renderable() && !dictionary_.bind_to(announced, MVP_DICT_ID)) {
        return;
    }
    forget_values();
    binding_ = Binding::BOUND;
    binding_epoch_ = meta.header.epoch;
    binding_generation_ = binding_generation_ + 1;
}

bool HubReceiver::outlived(const radio_session::RxMeta& meta) {
    if (binding_ != Binding::BOUND || meta.header.epoch == binding_epoch_) {
        return false;
    }
    // radio_session refuses an older epoch, so a different one is newer: the Hub restarted.
    // dict_id is unique only within (src, epoch) (docs/14), so the binding ends with the boot
    // it was made under, and what the Hub said before is no longer current (D-086).
    counters_.hub_restarts = counters_.hub_restarts + 1;
    forget_values();
    binding_ = Binding::WAITING_FOR_HUB;
    binding_generation_ = binding_generation_ + 1;
    return true;
}

void HubReceiver::mismatch() {
    if (binding_ != Binding::DICTIONARY_MISMATCH) {
        counters_.dictionary_mismatches = counters_.dictionary_mismatches + 1;
        forget_values();
        binding_ = Binding::DICTIONARY_MISMATCH;
        binding_generation_ = binding_generation_ + 1;
    }
}

void HubReceiver::on_project_beacon(const radio_session::RxMeta& meta,
                                    const beacon::ProjectBeacon& body) {
    if (meta.header.src != HUB_ADDRESS) {
        counters_.dropped_not_hub = counters_.dropped_not_hub + 1;
        return;
    }
    counters_.project_beacons = counters_.project_beacons + 1;
    // A new boot's beacon ends the old boot's binding before it is judged: only a beacon from
    // the new epoch can bind again.
    outlived(meta);

    if (has_expectation_) {
        const beacon::ProjectBeaconVerdict verdict = beacon::evaluate_project_beacon(expectation_, body);
        has_verdict_ = true;
        last_verdict_ = verdict;
        if (verdict == beacon::ProjectBeaconVerdict::OUT_OF_SYNC) {
            mismatch();
            return;
        }
        if (verdict != beacon::ProjectBeaconVerdict::CANDIDATE_HUB) {
            // Another Hub ID, a lower revision or another channel. Any enrolled device could
            // have sent it, so it changes nothing.
            counters_.beacons_ignored = counters_.beacons_ignored + 1;
            return;
        }
        counters_.candidates = counters_.candidates + 1;
        hub_revision_ = body.project_revision;
        hub_mac_ = meta.source_mac;
        // The MAC is the link-level source, never a body field (D-046).
        candidate_mac_ = meta.source_mac;
        candidate_pending_ = true;
        bind(meta, body);
        return;
    }

    hub_revision_ = body.project_revision;
    hub_mac_ = meta.source_mac;
    // radio_session has refused another project's beacon already. What is left to decide is
    // whether the Hub is using this device's dictionary.
    const bool same = dictionary_.is_parsed() &&
                      std::memcmp(body.signal_dictionary_sha256.data(), dictionary_.identity().data(),
                                  beacon::DICTIONARY_HASH_BYTES) == 0;
    if (same) {
        bind(meta, body);
        return;
    }
    mismatch();
}

void HubReceiver::on_status_beacon(const radio_session::RxMeta& meta,
                                   const beacon::StatusBeacon& body) {
    if (meta.header.src != HUB_ADDRESS) {
        counters_.dropped_not_hub = counters_.dropped_not_hub + 1;
        return;
    }
    counters_.status_beacons = counters_.status_beacons + 1;
    hub_streaming_ = (body.status_flags & beacon::STATUS_FLAG_STREAMING) != 0;
}

void HubReceiver::on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) {
    if (meta.header.src != HUB_ADDRESS) {
        counters_.dropped_not_hub = counters_.dropped_not_hub + 1;
        return;
    }
    counters_.rt_frames = counters_.rt_frames + 1;
    if (outlived(meta)) {
        // The new boot's RT came before its beacon. Its dict_id names nothing yet (D-086).
        counters_.dropped_other_epoch = counters_.dropped_other_epoch + 1;
        return;
    }
    if (binding_ != Binding::BOUND) {
        counters_.dropped_unbound = counters_.dropped_unbound + 1;
        return;
    }

    const uint32_t now_ms = clock_ == nullptr ? 0 : clock_();
    const uint64_t t_us = body.header().t_us;
    if (have_frame_ && t_us <= last_t_us_) {
        // Latest value wins. An older frame applied now would refresh its groups with data the
        // newest frame already superseded. Every frame here is from the binding's epoch, so
        // the two times are on one clock.
        counters_.dropped_out_of_order = counters_.dropped_out_of_order + 1;
        return;
    }
    have_frame_ = true;
    last_t_us_ = t_us;
    snapshot_.note_frame(now_ms);

    wire::RtGroup group;
    for (std::size_t index = 0; index < body.group_count(); index = index + 1) {
        if (!body.group_at(index, group)) {
            continue;
        }
        const gauge_ui::IngestStatus status =
            gauge_ui::apply_rt_group(snapshot_, dictionary_, body.header(), group, now_ms);
        if (status != gauge_ui::IngestStatus::OK) {
            counters_.groups_refused = counters_.groups_refused + 1;
            continue;
        }
        const uint8_t group_index = group_of(group.present);
        if (group_index < gauge_ui::MAX_ACQUISITION_GROUPS) {
            group_t_us_[group_index] = t_us;
        }
        counters_.groups_applied = counters_.groups_applied + 1;
    }
}

bool HubReceiver::receiving(uint32_t now_ms) const {
    return binding_ == Binding::BOUND && have_frame_ && !snapshot_.sender_silent(now_ms);
}

bool HubReceiver::group_stale(uint8_t group, uint32_t now_ms) const {
    return !receiving(now_ms) || snapshot_.group_is_stale(dictionary_, group, now_ms);
}

bool HubReceiver::slot_valid(uint8_t slot, uint32_t now_ms) const {
    return receiving(now_ms) && snapshot_.slot_is_fresh(dictionary_, slot, now_ms);
}

float HubReceiver::slot_value(uint8_t slot) const {
    return snapshot_.value_for_slot(slot);
}

bool HubReceiver::group_heard(uint8_t group) const {
    const gauge_ui::GroupState& state = snapshot_.group_state(group);
    return state.ever_updated && state.reported_age_ms != gauge_ui::AGE_MS_STALE_UNKNOWN;
}

uint32_t HubReceiver::group_hub_age_ms(uint8_t group) const {
    if (!group_heard(group) || group >= gauge_ui::MAX_ACQUISITION_GROUPS) {
        return gauge_ui::AGE_MS_STALE_UNKNOWN;
    }
    // A silent Hub's clock stops with its last frame, so the age stops too; the receiver's own
    // clock is what marks the group stale.
    const uint64_t since_ms = (last_t_us_ - group_t_us_[group]) / 1000u;
    const uint64_t hub_age = snapshot_.group_state(group).reported_age_ms + since_ms;
    return static_cast<uint32_t>(hub_age > AGE_SATURATED_MS ? AGE_SATURATED_MS : hub_age);
}

}  // namespace rt_receiver
}  // namespace obduck
