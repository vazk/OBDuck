#pragma once

// The Hub's RT publication from a simulated source (MVP-PLAN.md step 4b, D-069).
//
// Until step 2 defines the runtime telemetry plan, a provisioned Hub publishes one topic of
// simulated values for the signals in its provisioned dictionary, with per-acquisition-group
// ages, under its provisioned broadcast key, and the two beacons at 1 s (D-049, D-068). This
// component is that publisher, written against radio_session only, so it runs on the host
// over link_loopback exactly as it runs on the Hub over ESP-NOW (invariant 9).
//
// THE PLAN, NOT THE DICTIONARY. The publisher needs five facts from the dictionary: the topic,
// each declared acquisition group's member slots and rate, which slots are booleans, and each
// slot's unit. They arrive as a TopicPlan, built by whoever parsed the dictionary. That keeps
// this component, and so fw_hub, from depending on the Gauge's display component (gauge_ui):
// on the Hub the plan is built by product_stack, which already holds the injected canonical
// parser (D-068).
//
// RANGES BY UNIT, NOT BY SIGNAL. Each value is a sine whose period comes from the slot index,
// across a range chosen by the slot's declared unit: rpm 0..8000, V 11..15, and the others in
// rt_publisher.cpp. The dictionary declares a unit for every signal and no range, so the unit
// is all there is to go on. Nothing here knows what a signal means: two slots in rpm sweep
// alike, a unit not in the table sweeps 0..100, and booleans alternate. No vehicle's
// constants either: the spans fit any road vehicle, nothing but this simulation reads them,
// and a vehicle's own numbers come from its profile (lib_firmware/README.md).
//
// ONE GROUP CAN BE HELD. A held group is simply not emitted while its window is open: frames
// keep flowing and stop mentioning it, which is the stale case a frame-level timeout cannot
// see (invariant 2) and the one step 4b's exit names.
//
// AN EMITTED GROUP IS COMPLETE (D-063): every member, in one wire group, never split.
//
// dict_id. docs/14 has the Hub assign it at join and bind it to the full dictionary hash in
// the authenticated JoinAccept. MVP has no join yet, and a receive-only Bridge never joins.
// So the Hub uses one fixed value, MVP_DICT_ID, and its group-authenticated ProjectBeacon
// carries the full hash it stands for, as the protocol bench does. That is an MVP
// arrangement, recorded in fw_hub/README.md, not a wire-format decision.
//
// Time is caller-supplied. Nothing here reads a clock or allocates.

#include "obduck/beacon/beacon.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/wire/rt.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace rt_publisher {

// docs/11-addressing-and-roles.md: the Hub is logical address 0x01.
constexpr uint8_t HUB_ADDRESS = 0x01;

// See the comment at the top of this file.
constexpr uint8_t MVP_DICT_ID = 1;

// The Gauge's runtime dictionary holds at most eight acquisition groups, and the publisher
// emits every due group of one topic in one frame.
constexpr std::size_t MAX_GROUPS = 8;

// docs/14: a unit is at most 11 bytes; one more for the terminator.
constexpr std::size_t MAX_UNIT_BYTES = 12;

struct GroupPlan {
    // The group's active member slots. A wire group carries exactly these.
    uint16_t members = 0;
    // From the declared rate: how often the group is acquired and emitted.
    uint32_t period_ms = 0;
};

struct TopicPlan {
    uint8_t dict_id = MVP_DICT_ID;
    uint8_t topic_id = 0;
    std::size_t group_count = 0;
    GroupPlan groups[MAX_GROUPS];
    // Slots declared `bool`: simulated as 0 or 1, never a fraction.
    uint16_t boolean_slots = 0;
    // Each active slot's declared unit, terminated; empty for a slot not in the plan. The
    // simulated range comes from it (see the comment at the top of this file).
    char units[wire::MAX_SLOTS_PER_TOPIC][MAX_UNIT_BYTES] = {};
};

// One to MAX_GROUPS groups, each with members and a period, no slot in two groups.
bool plan_is_valid(const TopicPlan& plan);

// The period for a declared rate. A rate at or below zero, or above 1000 Hz, has none.
uint32_t period_for_rate(float rate_hz);

// A repeating window during which one group is not emitted. Each period is
// `period_ms - hold_ms` of normal publication then `hold_ms` of hold, so a Hub that has just
// booted shows everything working before anything goes stale.
struct HoldSchedule {
    bool enabled = false;
    uint8_t group = 0;
    uint32_t period_ms = 20000;
    uint32_t hold_ms = 5000;
};

bool hold_active(const HoldSchedule& hold, uint64_t now_ms);

class SimulatedTopic {
public:
    SimulatedTopic() = default;

    // False, and nothing attached, for a plan that is not valid.
    bool attach(const TopicPlan& plan);

    bool is_attached() const {
        return attached_;
    }

    const TopicPlan& plan() const {
        return plan_;
    }

    void set_hold(const HoldSchedule& hold) {
        hold_ = hold;
    }

    const HoldSchedule& hold() const {
        return hold_;
    }

    // Writes every group due at `now_ms` into `out`, in plan order, and returns how many.
    // A group is due on its cadence; each emitted group is acquired at the instant it fell
    // due, so its age is how late this call is. A held group is not written, and its
    // cadence carries on as if it had been.
    std::size_t sample(uint64_t now_ms, wire::RtGroup* out, std::size_t capacity);

    // The value a slot carries at `now_ms`. Exposed so a test can check a received value
    // against the waveform that produced it.
    float value_for_slot(uint8_t slot, uint64_t now_ms) const;

private:
    bool attached_ = false;
    TopicPlan plan_;
    HoldSchedule hold_;
    bool started_ = false;
    uint64_t next_due_ms_[MAX_GROUPS] = {};
};

// What the beacons say about this Hub. All of it comes from the active configuration and
// the boot identity; nothing is compiled in.
struct HubIdentity {
    beacon::ProjectId project_id = {};
    beacon::DeviceId hub_device_id = {};
    uint32_t project_revision = 0;
    beacon::DictionaryHash dictionary_sha256 = {};
    uint8_t espnow_channel = 0;
    beacon::BootNonce boot_nonce = {};
};

// Told what the publisher acquired, once per tick, on the publisher's own task. The Hub serves
// its own RT to a directly attached Console through one of these (hub_runtime's
// HubTelemetry, D-081).
//
// `acquired` holds the groups acquired at this tick, often none, and each carries the age it
// was sent with. The call comes after the frame was handed to the radio, and whether or not
// the radio took it: what the Hub acquired does not depend on the air.
//
// It must not block and must not wait for anything. It runs inside the acquisition's own
// cadence, and nothing a Console does may slow that (docs/17 § Live telemetry and commands).
class RtObserver {
public:
    virtual ~RtObserver() = default;
    virtual void on_tick(uint64_t now_us, const wire::RtGroup* acquired, std::size_t count) = 0;
};

struct PublisherCounters {
    uint32_t rt_frames = 0;
    uint32_t rt_groups = 0;
    uint32_t project_beacons = 0;
    uint32_t status_beacons = 0;
    uint32_t send_failures = 0;
    radio_session::SendStatus last_failure = radio_session::SendStatus::OK;
};

class HubPublisher {
public:
    // The session must already be configured with the Hub's address, project and key, and
    // its sequencer started (D-045); until then every send is refused and counted.
    HubPublisher(radio_session::RadioSession& session, SimulatedTopic& source);

    HubPublisher(const HubPublisher& other) = delete;
    HubPublisher& operator=(const HubPublisher& other) = delete;

    // Starts publication: one ProjectBeacon and one StatusBeacon at once, then RT. False
    // when the source has no plan.
    bool start(const HubIdentity& identity, uint64_t now_ms);

    // Safe from another task.
    bool is_started() const {
        return started_.load(std::memory_order_acquire);
    }

    // RT for the current boot only (D-049). start() streams; set_streaming(false) stops RT
    // frames and set_streaming(true) resumes them. Nothing is persisted, so the next boot
    // streams again. The beacons continue either way, and the StatusBeacon's streaming flag
    // says which. Acquisition continues too: the source keeps its cadence and the observer
    // keeps hearing it, so a Console's view stays live while the radio is quiet.
    //
    // Safe from another task: the request is a word the next tick reads, and a tick that
    // sees it change sends a StatusBeacon at once, within the beacon rate limit.
    void set_streaming(bool enabled);

    // The desired state, whether or not the publisher has started. Safe from another task.
    bool streaming_requested() const;

    // Whether RT frames go out: started, and not stopped. Safe from another task.
    bool streaming() const;

    // The StatusBeacon's state_revision, which increments after every successful state
    // mutation (docs/14). A change sends a StatusBeacon at once, as a streaming change does.
    // Safe from another task.
    void set_state_revision(uint32_t revision);

    // The state revision last set, as the next StatusBeacon carries it. The Hub's radio
    // GetStatus reports it, so the beacon and the report agree. Safe from another task.
    uint32_t state_revision() const {
        return state_revision_.load(std::memory_order_acquire);
    }

    // One step: the beacons that are due, then one RT frame carrying every group due now,
    // then the observer. `now_us` is the Hub's monotonic time since boot, which is the
    // frame's t_us.
    void tick(uint64_t now_us);

    // Before start(), or null to detach. Called from tick() only, so on tick()'s task.
    void set_observer(RtObserver* observer) {
        observer_ = observer;
    }

    const PublisherCounters& counters() const {
        return counters_;
    }

private:
    void record(radio_session::SendStatus status);

    radio_session::RadioSession& session_;
    SimulatedTopic& source_;
    RtObserver* observer_ = nullptr;
    HubIdentity identity_;
    beacon::BeaconScheduler beacons_;
    std::atomic<bool> started_{false};
    // Written by any task, read by tick(). What tick() last acted on is beside each.
    std::atomic<bool> streaming_requested_{true};
    std::atomic<uint32_t> state_revision_{0};
    bool streaming_applied_ = true;
    uint32_t state_revision_applied_ = 0;
    PublisherCounters counters_;
    wire::RtGroup groups_[MAX_GROUPS];
};

}  // namespace rt_publisher
}  // namespace obduck
