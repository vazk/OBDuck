#include "obduck/can/frame.hpp"

namespace obduck {
namespace can {

bool is_valid_frame(const Frame& frame) {
    if (frame.dlc > CAN_MAX_DATA_BYTES) {
        return false;
    }
    const uint32_t id_max = frame.extended ? CAN_EXTENDED_ID_MAX : CAN_STANDARD_ID_MAX;
    return frame.id <= id_max;
}

uint32_t bitrate_bits_per_second(Bitrate bitrate) {
    switch (bitrate) {
        case Bitrate::KBIT_10:
            return 10000;
        case Bitrate::KBIT_20:
            return 20000;
        case Bitrate::KBIT_50:
            return 50000;
        case Bitrate::KBIT_100:
            return 100000;
        case Bitrate::KBIT_125:
            return 125000;
        case Bitrate::KBIT_250:
            return 250000;
        case Bitrate::KBIT_500:
            return 500000;
        case Bitrate::KBIT_800:
            return 800000;
        case Bitrate::MBIT_1:
            return 1000000;
    }

    return 0;
}

bool bitrate_from_index(uint8_t index, Bitrate& bitrate_out) {
    if (index >= BITRATE_COUNT) {
        return false;
    }
    bitrate_out = static_cast<Bitrate>(index);
    return true;
}

}  // namespace can
}  // namespace obduck
