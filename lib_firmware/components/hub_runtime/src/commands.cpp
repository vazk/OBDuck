// The Hub's runtime state behind ExecuteCommand. See commands.hpp.

#include "obduck/hub_runtime/commands.hpp"

namespace obduck {
namespace hub_runtime {
namespace {

using usb_protocol::CommandKind;
using usb_protocol::CommandOutcome;
using usb_protocol::DetailCode;
using usb_protocol::StatusCode;

CommandOutcome outcome(StatusCode status, DetailCode detail, const char* reason, bool changed) {
    CommandOutcome result;
    result.status = status;
    result.detail_code = static_cast<uint32_t>(detail);
    result.reason = reason;
    result.changed = changed;
    return result;
}

}  // namespace

HubCommands::HubCommands(rt_publisher::HubPublisher& publisher) : publisher_(publisher) {}

void HubCommands::set_plan(uint32_t plan_id) {
    plan_id_ = plan_id;
    has_plan_ = true;
}

CommandOutcome HubCommands::execute(const usb_protocol::CommandRequest& command,
                                    uint32_t state_revision) {
    switch (command.kind) {
        case CommandKind::SET_STREAMING: {
            // A desired state, never a toggle: asking for what is already asked for changes
            // nothing, and the revision stays where it is.
            const bool changed = publisher_.streaming_requested() != command.enabled;
            if (changed) {
                // The revision first, so the StatusBeacon the change triggers carries both.
                publisher_.set_state_revision(state_revision);
                publisher_.set_streaming(command.enabled);
            }
            return outcome(StatusCode::OK, DetailCode::NONE, "", changed);
        }
        case CommandKind::SELECT_TELEMETRY_PLAN:
            if (has_plan_ && command.plan_id == plan_id_) {
                // The one plan is already the selected one.
                return outcome(StatusCode::OK, DetailCode::NONE, "", false);
            }
            return outcome(StatusCode::NOT_FOUND, DetailCode::NONE, "PLAN_NOT_FOUND", false);
        case CommandKind::START_LOG:
        case CommandKind::STOP_LOG:
        case CommandKind::ADD_LOG_MARKER:
        case CommandKind::GET_LOG_STATUS:
            // The MVP Hub has no log storage, and the Console records the log (D-095). Until
            // the Hub has storage these are a feature this build does not have, UNSUPPORTED, as
            // GetLogStatus answers on the radio (D-083). No state makes StopLog wrong: it
            // ensures no log exists (D-064), so WRONG_STATE would misname it (D-093).
            return outcome(StatusCode::UNSUPPORTED, DetailCode::NOT_IMPLEMENTED_IN_THIS_BUILD,
                           "NO_LOG_STORAGE", false);
        case CommandKind::GET_STATUS:
        case CommandKind::NONE:
            break;
    }
    // GetStatus and an unset command are the dispatcher's to answer; one arriving here is
    // refused rather than taken for success.
    return outcome(StatusCode::UNSUPPORTED, DetailCode::UNKNOWN_MESSAGE_TYPE, "", false);
}

}  // namespace hub_runtime
}  // namespace obduck
