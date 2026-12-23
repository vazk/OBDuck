#pragma once

// One classic CAN frame and the classic bitrates, as the Hub's CAN code sees them.
//
// Classic CAN only. The MVP and V1 Hub use the ESP32-S3's internal TWAI controller, which has
// no FD support (docs/03-hardware.md). A conditional CAN-FD variant would add its own frame
// type rather than widen this one, so nothing written against this type has to cope with a
// 64-byte payload it can never receive.

#include <array>
#include <cstddef>
#include <cstdint>

namespace obduck {
namespace can {

constexpr std::size_t CAN_MAX_DATA_BYTES = 8;

constexpr uint32_t CAN_STANDARD_ID_MAX = 0x7FF;
constexpr uint32_t CAN_EXTENDED_ID_MAX = 0x1FFFFFFF;

struct Frame {
    uint32_t id = 0;
    bool extended = false;
    // A remote frame carries a DLC and no data.
    bool remote = false;
    uint8_t dlc = 0;
    std::array<uint8_t, CAN_MAX_DATA_BYTES> data = {};
};

// True when the identifier fits its format and the DLC is 0 to 8.
bool is_valid_frame(const Frame& frame);

// The nine classic rates LAWICEL `S0` to `S8` name, in that order. The enumerator value is
// the `S` digit, so SLCAN can map its command without a table of its own.
enum class Bitrate : uint8_t {
    KBIT_10 = 0,
    KBIT_20 = 1,
    KBIT_50 = 2,
    KBIT_100 = 3,
    KBIT_125 = 4,
    KBIT_250 = 5,
    KBIT_500 = 6,
    KBIT_800 = 7,
    MBIT_1 = 8
};

constexpr uint8_t BITRATE_COUNT = 9;

uint32_t bitrate_bits_per_second(Bitrate bitrate);

// Maps an `S` digit (0 to 8) to a rate. False for anything else.
bool bitrate_from_index(uint8_t index, Bitrate& bitrate_out);

}  // namespace can
}  // namespace obduck
