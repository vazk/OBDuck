#pragma once

// The Hub's own RT as the Console's TelemetryEvent (MVP-PLAN.md gate G2, D-081).
//
// A Console directly attached to the Hub subscribes and receives decoded values with their
// dictionary's identity and per-group ages (docs/17 § Live telemetry and commands). This is
// that view. It is an rt_publisher::RtObserver: the publisher tells it, once per tick, which
// groups it acquired, and it keeps the newest value of every slot and when each group was
// acquired. At the subscribed rate it builds an event and hands it on.
//
// BACKPRESSURE NEVER REACHES ACQUISITION. Everything here runs inside the publisher's tick,
// after the frame went to the radio, and none of it waits: applying a group is a copy, and
// the event goes to usb_protocol::TelemetryPublisher, which keeps the newest and overwrites
// what the Console has not collected. A Console that stops reading costs a counted drop,
// never a late frame.
//
// THE HUB'S CLOCK. monotonic_us is the tick the event describes, on the Hub's clock, and
// every group's age_ms is measured from it to the instant the group was acquired: the age it
// was sent with, plus the time since. A group's age keeps growing while it is not acquired,
// which is how a held group goes stale here as it does on a Gauge.
//
// INVARIANT 2, AS THE BRIDGE REPORTS IT (D-084). A group is stale once it is older than its
// strictest member's max_age_ms, or was never acquired. A signal carries a value only while its
// group is not stale, so every member of a stale group is invalid together, whatever age the
// member itself declares; an invalid signal carries zero, never its last value. That is bridge_rx's rule, so a Console reads the same event from either source.
// Groups and slots are numbered as the dictionary numbers them, not as the publisher's plan
// does: a plan leaves out a group with no active member, and the Console names groups by the
// dictionary's index.
//
// Not thread-safe, and needs no lock: the publisher's task is the only caller of everything
// but attach(), which runs before the publisher starts.

#include "obduck/rt_publisher/rt_publisher.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/wire/rt.hpp"

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace hub_runtime {

constexpr std::size_t MAX_SLOTS = wire::MAX_SLOTS_PER_TOPIC;
constexpr std::size_t MAX_GROUPS = rt_publisher::MAX_GROUPS;

static_assert(usb_protocol::MAX_TELEMETRY_SIGNALS >= MAX_SLOTS,
              "an event holds a signal for every slot of the topic (D-081)");
static_assert(usb_protocol::MAX_ACQUISITION_GROUPS >= MAX_GROUPS,
              "an event holds an age for every group a dictionary may declare");

// What the view needs from the dictionary, read by product_stack's canonical parser so this
// component never depends on gauge_ui (see telemetry_layout.hpp there).
struct TelemetryLayout {
    // The dictionary's one topic. ExecuteCommand's SelectTelemetryPlan names the Hub's one
    // plan by it (docs/17); the view itself does not use it.
    uint8_t topic_id = 0;
    // Declared acquisition groups, in the dictionary's order. An event carries an age for
    // each, including a group with no active member, which is never acquired.
    std::size_t group_count = 0;
    // Bit k set: slot k is active. A retired slot is never sent.
    uint16_t active_slots = 0;
    // For each active slot: the dictionary index of its group, and its own max_age_ms.
    uint8_t slot_group[MAX_SLOTS] = {};
    uint16_t slot_max_age_ms[MAX_SLOTS] = {};
};

// One to MAX_GROUPS groups, at least one active slot, each in a declared group with a
// max_age_ms from 1 to 65534 (docs/14: 0 is never fresh and 65535 is the stale sentinel).
bool layout_is_valid(const TelemetryLayout& layout);

// Where events go, and whether anyone wants them. On the Hub, the product stack.
class TelemetryOutlet {
public:
    virtual ~TelemetryOutlet() = default;
    // The rate a subscribed Console was granted; zero while none is subscribed. Read on the
    // publisher's task, so it must be safe to read while the product task changes it.
    virtual uint32_t granted_hz() const = 0;
    // Must not block. usb_protocol::TelemetryPublisher::publish() is what a device uses.
    virtual void publish(const usb_protocol::TelemetryEvent& event) = 0;
};

struct TelemetryCounters {
    uint32_t groups_applied = 0;
    // Acquired groups that were not one declared group's active members: a present slot that
    // is retired or unknown, or slots of two groups in one wire group. The Hub's plan comes
    // from the same dictionary, so a nonzero count is a bug, not a condition.
    uint32_t groups_refused = 0;
    uint32_t events_published = 0;
};

class HubTelemetry : public rt_publisher::RtObserver {
public:
    explicit HubTelemetry(TelemetryOutlet& outlet);

    HubTelemetry(const HubTelemetry& other) = delete;
    HubTelemetry& operator=(const HubTelemetry& other) = delete;

    // The layout and the identity of the dictionary it was read from, which every event
    // names. False, and nothing published, for a layout that is not valid.
    bool attach(const TelemetryLayout& layout, const usb_protocol::Sha256& dictionary_sha256);

    bool is_attached() const {
        return attached_;
    }

    // The publisher's tick: apply what was acquired, then publish an event when the
    // subscribed rate says one is due.
    void on_tick(uint64_t now_us, const wire::RtGroup* acquired, std::size_t count) override;

    // The Console's view at `now_us`, on the Hub's clock. Every active slot and every
    // declared group, whether or not anything was acquired yet.
    void build_event(uint64_t now_us, usb_protocol::TelemetryEvent& out) const;

    const TelemetryCounters& counters() const {
        return counters_;
    }

private:
    void apply_group(uint64_t now_us, const wire::RtGroup& group);
    uint16_t group_max_age_ms(uint8_t group) const;
    // Milliseconds from the group's acquisition to `now_us`, saturating one below the stale
    // sentinel; the sentinel itself for a group not acquired.
    uint16_t group_age_ms(uint8_t group, uint64_t now_us) const;

    TelemetryOutlet& outlet_;
    bool attached_ = false;
    TelemetryLayout layout_;
    usb_protocol::Sha256 dictionary_sha256_;

    // Per declared group: acquired at least once with a known age, and when.
    bool group_acquired_[MAX_GROUPS] = {};
    uint64_t group_acquired_us_[MAX_GROUPS] = {};
    // Per slot: the newest value, and whether there is one.
    bool slot_has_value_[MAX_SLOTS] = {};
    float slot_value_[MAX_SLOTS] = {};

    bool publishing_ = false;
    uint64_t last_event_us_ = 0;
    TelemetryCounters counters_;
    // A member, not a local: an event is a few hundred bytes the publisher's task stack does
    // not need to carry.
    usb_protocol::TelemetryEvent event_;
};

}  // namespace hub_runtime
}  // namespace obduck
