#pragma once

// A receiver's view of the Hub's RT broadcast: which frames count, the latest value of every
// slot, and whether each acquisition group is still true. Shared by the receive-only Bridge
// (bridge_rx, step 4b) and the Gauge (step 5), so both decide freshness by one rule.
//
// A radio_session::Receiver: the session has already authenticated every frame under the
// provisioned broadcast key, refused replays and decoded the body. Nothing here sends.
//
// INVARIANT 1. The dictionary is the one the device's bundle carries, parsed by the caller and
// not bound. It binds only when the Hub's group-authenticated ProjectBeacon names the same
// SHA-256, and a beacon naming another dictionary unbinds it: no value is shown under a
// dictionary the device cannot prove the Hub is using. The binding covers rt_publisher's fixed
// MVP dict_id.
//
// A GAUGE ALSO CHECKS WHO IS ASKING (set_expectation()). With an expectation the beacon is
// judged by beacon::evaluate_project_beacon(): the provisioned project and Hub, a revision not
// lower than the Gauge's own (a higher one joins, D-084), the dictionary, and the channel. Only
// a CANDIDATE_HUB verdict binds, and its link-level source MAC is kept for the device to
// install as a candidate peer outside the upcall (take_candidate()). OUT_OF_SYNC, another
// dictionary, unbinds. Any other verdict changes nothing, because an enrolled device holding
// the broadcast key could send it. The Bridge has no Hub ID in its bundle, so it sets no
// expectation and compares the dictionary only.
//
// INVARIANT 2, D-084. Freshness is per acquisition group, through gauge_ui's SignalSnapshot,
// the rules a Gauge's interpreter renders by: a group is stale once its age exceeds the smallest
// max_age_ms its members declare, and then every member is invalid together. On top of that, a
// Hub silent for HUB_SILENCE_MS makes everything stale at once (step 4b's exit: a switched-off
// Hub shows no data within 500 ms), because a slow group's declared age can be longer.
//
// THE HUB'S CLOCK. A group's Hub age is the age it reported plus the time between the frame
// that carried it and the newest frame, both on the Hub's clock. The receiver's clock decides
// only staleness. A frame older than the newest one from the same Hub boot is dropped, because
// applying it would refresh a group with older data.
//
// A BINDING IS SCOPED TO THE HUB'S EPOCH (D-086). docs/14: dict_id is unique within (src,
// epoch), so the beacon that binds names the dictionary for its own epoch only. The epoch it came
// under is recorded. A frame from the Hub under another epoch is a Hub restart: the values are
// forgotten, the receiver goes back to WAITING_FOR_HUB and the binding generation moves. An RT
// frame that does so is dropped, and a beacon that does so is then judged as any other, so only
// a beacon from the new epoch binds again. The Gauge and the Bridge alike.
//
// Not thread-safe. The device serialises the upcalls and the readers.

#include "obduck/beacon/beacon.hpp"
#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/gauge_ui/snapshot.hpp"
#include "obduck/link/link.hpp"
#include "obduck/radio_session/radio_session.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace rt_receiver {

// docs/11-addressing-and-roles.md: the Hub is 0x01.
constexpr uint8_t HUB_ADDRESS = 0x01;

// rt_publisher::MVP_DICT_ID. Equal by test, not by include, so a receiver links nothing from
// the Hub's send side.
constexpr uint8_t MVP_DICT_ID = 1;

// Step 4b exit: a Hub that is switched off shows no data within 500 ms.
constexpr uint32_t HUB_SILENCE_MS = 500;

enum class Binding : uint8_t {
    // No acceptable ProjectBeacon from the Hub's current boot yet. Nothing is shown.
    WAITING_FOR_HUB = 0,
    // The Hub's beacon named this device's dictionary.
    BOUND = 1,
    // The Hub's beacon named another dictionary. Nothing is shown until it names this one.
    DICTIONARY_MISMATCH = 2
};

const char* binding_name(Binding binding);

struct ReceiverCounters {
    uint32_t project_beacons = 0;
    uint32_t status_beacons = 0;
    uint32_t rt_frames = 0;
    uint32_t groups_applied = 0;
    // RT that arrived before the dictionary was bound, or while it was mismatched.
    uint32_t dropped_unbound = 0;
    // Authenticated frames from a logical address other than the Hub's.
    uint32_t dropped_not_hub = 0;
    // A frame older than the newest one from the same Hub boot.
    uint32_t dropped_out_of_order = 0;
    // Groups the snapshot refused: another dict_id or topic, mixed groups, no known slot.
    uint32_t groups_refused = 0;
    uint32_t dictionary_mismatches = 0;
    // The Hub's epoch moved on while bound: it restarted, the binding ended and what it said
    // before is forgotten.
    uint32_t hub_restarts = 0;
    // RT from a new Hub epoch before that epoch's beacon bound the dictionary.
    uint32_t dropped_other_epoch = 0;
    // With an expectation: beacons judged neither a candidate nor out of sync (another Hub ID, a
    // lower revision, another channel). Ignored.
    uint32_t beacons_ignored = 0;
    // CANDIDATE_HUB verdicts.
    uint32_t candidates = 0;
};

// Monotonic milliseconds on the receiver's own clock.
using MillisClock = uint32_t (*)();

class HubReceiver : public radio_session::Receiver {
public:
    // `dictionary` is parsed and not yet bound, and outlives this object. A dictionary that did
    // not parse never binds.
    HubReceiver(gauge_ui::SignalDictionary& dictionary, MillisClock clock);

    // A Gauge's: what its bundle says the Hub's ProjectBeacon must carry. Set before frames
    // arrive.
    void set_expectation(const beacon::ProjectExpectation& expectation);

    void on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) override;
    void on_project_beacon(const radio_session::RxMeta& meta,
                           const beacon::ProjectBeacon& body) override;
    void on_status_beacon(const radio_session::RxMeta& meta,
                          const beacon::StatusBeacon& body) override;

    // True while the dictionary is bound and the Hub's RT arrived within HUB_SILENCE_MS.
    bool receiving(uint32_t now_ms) const;

    // Invariant 2 and D-084: the group is stale, never heard, or the Hub is silent.
    bool group_stale(uint8_t group, uint32_t now_ms) const;

    // The slot's value may be shown now: bound, receiving, a value that arrived and is not NaN,
    // in a group that is not stale.
    bool slot_valid(uint8_t slot, uint32_t now_ms) const;

    // The last value for the slot. Meaningless unless slot_valid().
    float slot_value(uint8_t slot) const;

    // True once the group was heard since binding, with an age the Hub did not mark stale.
    bool group_heard(uint8_t group) const;

    // The Hub's age for the group as of the newest frame, entirely on the Hub's clock, saturated
    // below the stale sentinel. Meaningful only when group_heard().
    uint32_t group_hub_age_ms(uint8_t group) const;

    // The newest frame's t_us, on the Hub's clock, or 0 before any.
    uint64_t newest_t_us() const {
        return have_frame_ ? last_t_us_ : 0;
    }

    // What a Gauge's interpreter renders from. Its silence limit is HUB_SILENCE_MS.
    const gauge_ui::SignalSnapshot& snapshot() const {
        return snapshot_;
    }

    const gauge_ui::SignalDictionary& dictionary() const {
        return dictionary_;
    }

    Binding binding() const {
        return binding_;
    }

    // Moves each time the binding changes. A Gauge's interpreter resolves names only against a
    // bound dictionary, so the Gauge calls LayoutInterpreter::set_dictionary() again when this
    // moves.
    uint32_t binding_generation() const {
        return binding_generation_;
    }

    const ReceiverCounters& counters() const {
        return counters_;
    }

    // With an expectation: the verdict on the latest ProjectBeacon from the Hub's address.
    beacon::ProjectBeaconVerdict last_verdict() const {
        return last_verdict_;
    }

    bool has_verdict() const {
        return has_verdict_;
    }

    // With an expectation: the source MAC of the latest CANDIDATE_HUB beacon, once per beacon.
    // False when none arrived since the last call.
    bool take_candidate(link::Address& mac_out);

    // What the Hub's beacons last said, for the log and GetStatus.
    uint32_t hub_revision() const {
        return hub_revision_;
    }

    bool hub_says_streaming() const {
        return hub_streaming_;
    }

    const link::Address& hub_mac() const {
        return hub_mac_;
    }

private:
    void forget_values();
    uint8_t group_of(uint16_t present) const;
    void bind(const radio_session::RxMeta& meta, const beacon::ProjectBeacon& body);
    // True when a frame from the Hub ended a binding made under another epoch.
    bool outlived(const radio_session::RxMeta& meta);
    void mismatch();

    gauge_ui::SignalDictionary& dictionary_;
    MillisClock clock_;
    gauge_ui::SignalSnapshot snapshot_;
    Binding binding_ = Binding::WAITING_FOR_HUB;
    // The Hub's epoch the binding beacon came under. Meaningful while BOUND.
    uint16_t binding_epoch_ = 0;
    uint32_t binding_generation_ = 0;
    ReceiverCounters counters_;

    bool has_expectation_ = false;
    beacon::ProjectExpectation expectation_;
    bool has_verdict_ = false;
    beacon::ProjectBeaconVerdict last_verdict_ = beacon::ProjectBeaconVerdict::FOREIGN_PROJECT;
    bool candidate_pending_ = false;
    link::Address candidate_mac_ = {};

    bool have_frame_ = false;
    uint64_t last_t_us_ = 0;
    // The t_us of the frame that last refreshed each group, on the Hub's clock.
    uint64_t group_t_us_[gauge_ui::MAX_ACQUISITION_GROUPS] = {};

    uint32_t hub_revision_ = 0;
    bool hub_streaming_ = false;
    link::Address hub_mac_ = {};
};

}  // namespace rt_receiver
}  // namespace obduck
