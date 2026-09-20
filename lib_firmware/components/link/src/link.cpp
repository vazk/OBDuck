#include "obduck/link/link.hpp"

namespace obduck {
namespace link {

const char* status_name(Status status) {
    switch (status) {
        case Status::OK:
            return "OK";
        case Status::NOT_STARTED:
            return "NOT_STARTED";
        case Status::PAYLOAD_TOO_LARGE:
            return "PAYLOAD_TOO_LARGE";
        case Status::QUEUE_FULL:
            return "QUEUE_FULL";
        case Status::UNKNOWN_PEER:
            return "UNKNOWN_PEER";
        case Status::INVALID_ARGUMENT:
            return "INVALID_ARGUMENT";
    }

    return "UNRECOGNISED_STATUS";
}

bool is_broadcast(const Address& address) {
    return address == ADDRESS_BROADCAST;
}

}  // namespace link
}  // namespace obduck
