#pragma once

// The one place this component knows the RT body exists.
//
// SignalSnapshot::apply_group() takes primitives - an age, a bitmap and a float array -
// precisely so the interpreter does not depend on step 4's unfinished decision. The
// fixed-layout candidate in `wire` is implemented; nanopb is still a live alternative
// (MVP-PLAN.md step 4), and "only one RT encoding is enabled in product firmware". Putting
// the coupling in a header of its own means that decision costs one adapter, not a rewrite
// of the render path.
//
// Both directions are here. apply_rt_group() is the receive path a Gauge uses in step 5.
// to_rt_group() converts a simulated group into the same struct the Hub would publish, so
// the step-3 bring-up exercises the decode side of the wire type rather than a private
// shortcut around it.
//
// Everything is inline and trivial by design: an adapter with logic in it is a second place
// for a bug about which slot is which.

#include "obduck/gauge_ui/sim_source.hpp"
#include "obduck/gauge_ui/snapshot.hpp"
#include "obduck/wire/rt.hpp"

#include <cstddef>
#include <cstring>

namespace obduck {
namespace gauge_ui {

static_assert(MAX_SLOTS_PER_TOPIC == wire::MAX_SLOTS_PER_TOPIC,
              "the UI's slot bound and the RT body's slot bound are the same D-055 number; "
              "if they can differ, one of them is wrong");

static_assert(AGE_MS_STALE_UNKNOWN == wire::RT_AGE_STALE_UNKNOWN,
              "the stale sentinel is the wire's, not the UI's");

// Applies one decoded RT group to the snapshot.
inline IngestStatus apply_rt_group(SignalSnapshot& snapshot, const SignalDictionary& dictionary,
                                   const wire::RtBodyHeader& header, const wire::RtGroup& group,
                                   uint32_t now_ms) {
    return snapshot.apply_group(dictionary, header.dict_id, header.topic_id, group.age_ms,
                                group.present, group.values, now_ms);
}

// Converts a simulated group into the RT body's group struct.
inline wire::RtGroup to_rt_group(const SampleGroup& sample) {
    wire::RtGroup group;
    group.age_ms = sample.age_ms;
    group.present = sample.present;
    std::memcpy(group.values, sample.values, sizeof(group.values));
    return group;
}

}  // namespace gauge_ui
}  // namespace obduck
