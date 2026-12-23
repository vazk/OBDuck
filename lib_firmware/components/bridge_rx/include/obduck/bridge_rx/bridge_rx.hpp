#pragma once

// The receive-only Bridge's view of the Hub's RT broadcast (MVP-PLAN.md step 4b, D-069).
//
// A radio_session::Receiver: the session has already authenticated every frame under the
// provisioned broadcast key, refused replays and decoded the body. This decides which frames
// count, keeps the latest value and per-group freshness, and builds the Console's
// TelemetryEvent. It sends nothing: there is no path from here to a radio send.
//
// INVARIANT 1. The Bridge's dictionary is the one its bundle carries, parsed by the caller and
// not bound. It binds only when the Hub's group-authenticated ProjectBeacon names the same
// SHA-256. A beacon naming another dictionary unbinds it: no value is shown under a dictionary
// the Bridge cannot prove the Hub is using. The binding covers rt_publisher's fixed MVP
// dict_id; see fw_bridge/README.md for why there is no join.
//
// INVARIANT 2. Freshness is per acquisition group, through gauge_ui's SignalSnapshot (the
// same rules a Gauge renders by, D-063 included). A group not heard within a member's
// max_age_ms makes that member invalid, and an invalid signal carries no value, never its
// last one. On top of that, a Hub that falls silent for HUB_SILENCE_MS makes everything
// stale at once: step 4b's exit asks that a switched-off Hub shows no data within 500 ms,
// and a slow group's declared age can be longer than that.
//
// THE HUB'S CLOCK, UNCHANGED. TelemetryEvent.monotonic_us is the t_us of the newest frame,
// on the Hub's clock. Each group's age_ms is the Hub's own: the age it reported, plus the
// time between the frame that carried it and the newest frame, both on the Hub's clock. The
// Bridge's clock decides only staleness. A frame older than the newest one from the same Hub
// boot is dropped, because applying it would refresh a group with older data.
//
// Not thread-safe. On a device the radio delivery task calls the upcalls and another task
// builds events; the application serialises them.

#include "obduck/gauge_ui/dictionary.hpp"
#include "obduck/gauge_ui/snapshot.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/usb_protocol/messages.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace bridge_rx {

// docs/11-addressing-and-roles.md: the Hub is 0x01, and device B starts at 0x10. The Bridge
// is in no roster, so its address is never assigned; it only fills the session's own-address
// field, which a receive-only device never puts on the air.
constexpr uint8_t HUB_ADDRESS = 0x01;
constexpr uint8_t BRIDGE_ADDRESS = 0x10;

// rt_publisher::MVP_DICT_ID. Equal by test, not by include, so the Bridge links nothing
// from the Hub's send side.
constexpr uint8_t MVP_DICT_ID = 1;

// Step 4b exit: a Hub that is switched off shows no data within 500 ms.
constexpr uint32_t HUB_SILENCE_MS = 500;

enum class Binding : uint8_t {
    // No ProjectBeacon from the Hub yet. Nothing is shown.
    WAITING_FOR_HUB = 0,
    // The Hub's beacon named this Bridge's dictionary.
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
    // The Hub's epoch moved on: it restarted, and what it said before is forgotten.
    uint32_t hub_restarts = 0;
};

// Monotonic milliseconds on the Bridge's own clock.
using MillisClock = uint32_t (*)();

class BridgeReceiver : public radio_session::Receiver {
public:
    // `dictionary` is parsed and not yet bound, and outlives this object. A dictionary that
    // did not parse never binds.
    BridgeReceiver(gauge_ui::SignalDictionary& dictionary, MillisClock clock);

    void on_rt(const radio_session::RxMeta& meta, const wire::RtReader& body) override;
    void on_project_beacon(const radio_session::RxMeta& meta,
                           const beacon::ProjectBeacon& body) override;
    void on_status_beacon(const radio_session::RxMeta& meta,
                          const beacon::StatusBeacon& body) override;

    // The Console's view at `now_ms`: every active signal of the dictionary, each with a
    // value only while it is fresh, and every declared group's age and staleness.
    void build_event(uint32_t now_ms, usb_protocol::TelemetryEvent& out) const;

    // True while the dictionary is bound and the Hub's RT arrived within HUB_SILENCE_MS.
    bool receiving(uint32_t now_ms) const;

    Binding binding() const {
        return binding_;
    }

    const ReceiverCounters& counters() const {
        return counters_;
    }

    // What the Hub's beacons last said, for the log. Informational: the Bridge decides
    // nothing on the Hub's revision (whether revisions must match is an open question).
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
    uint16_t group_max_age_ms(uint8_t group) const;

    gauge_ui::SignalDictionary& dictionary_;
    MillisClock clock_;
    gauge_ui::SignalSnapshot snapshot_;
    Binding binding_ = Binding::WAITING_FOR_HUB;
    ReceiverCounters counters_;

    bool have_frame_ = false;
    uint16_t last_epoch_ = 0;
    uint64_t last_t_us_ = 0;
    uint32_t last_frame_ms_ = 0;
    // The t_us of the frame that last refreshed each group, on the Hub's clock.
    uint64_t group_t_us_[gauge_ui::MAX_ACQUISITION_GROUPS] = {};

    uint32_t hub_revision_ = 0;
    bool hub_streaming_ = false;
    link::Address hub_mac_ = {};
};

}  // namespace bridge_rx
}  // namespace obduck
