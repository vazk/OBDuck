#pragma once

// The Hub's runtime state behind ExecuteCommand (MVP-PLAN.md step 7, D-082).
//
// usb_protocol's dispatcher has already refused anyone but the directly attached Console,
// checked the request through boot_identity::CommandTarget (the boot nonce first, then its
// result cache) and checked the project revision by the time it calls execute(). What is left
// is the domain: what each command does to the Hub.
//
// IDEMPOTENT BY DOMAIN STATE (D-064). Every command sets a state rather than toggling one, and
// reports `changed` only when the state really moved, so the state revision moves only then.
// A retry the result cache no longer holds executes again and changes nothing, the revision
// included.
//
//   SetStreaming         the desired RT state for the current boot only (D-049): the
//                        publisher stops or resumes RT frames, its beacons continue, and
//                        nothing is persisted, so a reboot streams again. A Hub whose radio is
//                        not running takes the desired state and keeps reporting what is true
//                        (GetStatus `streaming` and its faults), as D-049 asks of a fault.
//   SelectTelemetryPlan  The Hub holds one plan, its dictionary's topic, whose plan_id is the
//                        dictionary's topic.id (docs/17). Selecting it changes nothing; any
//                        other plan is NOT_FOUND.
//   StartLog, StopLog,   UNSUPPORTED (NOT_IMPLEMENTED_IN_THIS_BUILD) until the Hub has log
//                        storage (D-093, D-095): in MVP the Console records the log.
//   AddLogMarker,
//   GetLogStatus
//
// The product task is the only caller of execute(). The publisher's controls it uses are safe
// to call from there while the publisher's own task runs.

#include "obduck/rt_publisher/rt_publisher.hpp"
#include "obduck/usb_protocol/dispatcher.hpp"

#include <cstdint>

namespace obduck {
namespace hub_runtime {

class HubCommands : public usb_protocol::CommandExecutor {
public:
    // The publisher whose RT SetStreaming starts and stops. It may not have started: an
    // unprovisioned Hub's never does.
    explicit HubCommands(rt_publisher::HubPublisher& publisher);

    HubCommands(const HubCommands& other) = delete;
    HubCommands& operator=(const HubCommands& other) = delete;

    // The telemetry plan the active configuration defines. Without one, every plan is
    // NOT_FOUND.
    void set_plan(uint32_t plan_id);

    usb_protocol::CommandOutcome execute(const usb_protocol::CommandRequest& command,
                                         uint32_t state_revision) override;

private:
    rt_publisher::HubPublisher& publisher_;
    bool has_plan_ = false;
    uint32_t plan_id_ = 0;
};

}  // namespace hub_runtime
}  // namespace obduck
