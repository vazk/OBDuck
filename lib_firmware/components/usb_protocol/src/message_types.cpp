#include "obduck/usb_protocol/message_types.hpp"
#include "obduck/usb_protocol/messages.hpp"

namespace obduck {
namespace usb_protocol {

bool is_registered_type(uint16_t message_type) {
    switch (static_cast<MessageType>(message_type)) {
        case MessageType::HELLO:
        case MessageType::GET_STATUS:
        case MessageType::BEGIN_PROVISION:
        case MessageType::WRITE_PROVISION_CHUNK:
        case MessageType::GET_PROVISION_STATUS:
        case MessageType::COMMIT_PROVISION:
        case MessageType::ABORT_PROVISION:
        case MessageType::SUBSCRIBE_TELEMETRY:
        case MessageType::UNSUBSCRIBE_TELEMETRY:
        case MessageType::TELEMETRY_EVENT:
        case MessageType::IDENTIFY_GAUGE:
        case MessageType::LIST_LOGS:
        case MessageType::OPEN_LOG:
        case MessageType::READ_LOG_CHUNK:
        case MessageType::CLOSE_LOG:
        case MessageType::GET_CAN_MODE:
        case MessageType::SET_CAN_MODE:
        case MessageType::SET_DIAGNOSTIC_POLLER:
        case MessageType::EXECUTE_COMMAND:
        case MessageType::BEGIN_OBJECT_TRANSFER:
        case MessageType::WRITE_OBJECT_CHUNK:
        case MessageType::GET_OBJECT_TRANSFER_STATUS:
        case MessageType::COMMIT_OBJECT_TRANSFER:
        case MessageType::ABORT_OBJECT_TRANSFER:
        case MessageType::GET_OBJECT_STATUS:
            return true;
        default:
            return false;
    }
}

bool is_object_transfer_type(uint16_t message_type) {
    switch (static_cast<MessageType>(message_type)) {
        case MessageType::BEGIN_OBJECT_TRANSFER:
        case MessageType::WRITE_OBJECT_CHUNK:
        case MessageType::GET_OBJECT_TRANSFER_STATUS:
        case MessageType::COMMIT_OBJECT_TRANSFER:
        case MessageType::ABORT_OBJECT_TRANSFER:
        case MessageType::GET_OBJECT_STATUS:
            return true;
        default:
            return false;
    }
}

bool is_local_usb_only(uint16_t message_type) {
    switch (static_cast<MessageType>(message_type)) {
        // "SetCanMode and SetDiagnosticPoller are accepted only on the Hub's directly
        // attached Console product USB interface. There is no radio message that tunnels or
        // aliases them."
        case MessageType::SET_CAN_MODE:
        case MessageType::SET_DIAGNOSTIC_POLLER:
        // "In MVP, ExecuteCommand exists only on the Hub's directly attached Console product
        // USB dispatcher. There is no radio alias for it." Implemented in step 7; the
        // boundary is enforced from now so the type cannot arrive over radio in the interim.
        case MessageType::EXECUTE_COMMAND:
        // MVP authorizes secret provisioning through direct physical USB possession. V1
        // wireless provisioning is a separate protocol in docs/16-v1-wireless-provisioning.md,
        // not a radio alias of these types.
        case MessageType::BEGIN_PROVISION:
        case MessageType::WRITE_PROVISION_CHUNK:
        case MessageType::GET_PROVISION_STATUS:
        case MessageType::COMMIT_PROVISION:
        case MessageType::ABORT_PROVISION:
        // D-094: the object transfer and IdentifyGauge are local-USB-only, as provisioning is.
        // MVP's authority is physical possession of the USB port; V1's radio delivery is its
        // own path, not an alias of these types.
        case MessageType::IDENTIFY_GAUGE:
        case MessageType::BEGIN_OBJECT_TRANSFER:
        case MessageType::WRITE_OBJECT_CHUNK:
        case MessageType::GET_OBJECT_TRANSFER_STATUS:
        case MessageType::COMMIT_OBJECT_TRANSFER:
        case MessageType::ABORT_OBJECT_TRANSFER:
        case MessageType::GET_OBJECT_STATUS:
            return true;
        default:
            return false;
    }
}

bool mutates_hub_state(uint16_t message_type) {
    switch (static_cast<MessageType>(message_type)) {
        case MessageType::BEGIN_PROVISION:
        case MessageType::WRITE_PROVISION_CHUNK:
        case MessageType::COMMIT_PROVISION:
        case MessageType::ABORT_PROVISION:
        case MessageType::SUBSCRIBE_TELEMETRY:
        case MessageType::UNSUBSCRIBE_TELEMETRY:
        case MessageType::SET_CAN_MODE:
        case MessageType::SET_DIAGNOSTIC_POLLER:
        case MessageType::EXECUTE_COMMAND:
        case MessageType::BEGIN_OBJECT_TRANSFER:
        case MessageType::WRITE_OBJECT_CHUNK:
        case MessageType::COMMIT_OBJECT_TRANSFER:
        case MessageType::ABORT_OBJECT_TRANSFER:
            return true;
        // GetStatus, GetProvisionStatus, GetCanMode, Hello, the log reads, the two object
        // status queries and IdentifyGauge are queries. A Gauge may ask; it may not change
        // anything (D-048).
        default:
            return false;
    }
}

bool is_hub_only(uint16_t message_type) {
    switch (static_cast<MessageType>(message_type)) {
        case MessageType::GET_CAN_MODE:
        case MessageType::SET_CAN_MODE:
        case MessageType::SET_DIAGNOSTIC_POLLER:
        case MessageType::EXECUTE_COMMAND:
        case MessageType::SUBSCRIBE_TELEMETRY:
        case MessageType::UNSUBSCRIBE_TELEMETRY:
        case MessageType::TELEMETRY_EVENT:
        case MessageType::LIST_LOGS:
        case MessageType::OPEN_LOG:
        case MessageType::READ_LOG_CHUNK:
        case MessageType::CLOSE_LOG:
            return true;
        default:
            return false;
    }
}

bool is_served_by(uint16_t message_type, uint32_t device_kind) {
    if (!is_hub_only(message_type) || device_kind == DEVICE_ROLE_HUB) {
        return true;
    }
    if (device_kind != DEVICE_ROLE_BRIDGE) {
        return false;
    }
    switch (static_cast<MessageType>(message_type)) {
        case MessageType::SUBSCRIBE_TELEMETRY:
        case MessageType::UNSUBSCRIBE_TELEMETRY:
        case MessageType::TELEMETRY_EVENT:
            return true;
        default:
            return false;
    }
}

bool is_implemented_in_g2(uint16_t message_type) {
    switch (static_cast<MessageType>(message_type)) {
        case MessageType::HELLO:
        case MessageType::GET_STATUS:
        case MessageType::BEGIN_PROVISION:
        case MessageType::WRITE_PROVISION_CHUNK:
        case MessageType::GET_PROVISION_STATUS:
        case MessageType::COMMIT_PROVISION:
        case MessageType::ABORT_PROVISION:
        case MessageType::SUBSCRIBE_TELEMETRY:
        case MessageType::UNSUBSCRIBE_TELEMETRY:
        case MessageType::TELEMETRY_EVENT:
            return true;
        default:
            return false;
    }
}

}  // namespace usb_protocol
}  // namespace obduck
