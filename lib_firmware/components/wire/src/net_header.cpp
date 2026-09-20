#include "obduck/wire/net_header.hpp"

namespace obduck {
namespace wire {

bool is_known_plane(uint8_t plane) {
    return plane == static_cast<uint8_t>(Plane::RT) || plane == static_cast<uint8_t>(Plane::CTL) ||
           plane == static_cast<uint8_t>(Plane::BEACON);
}

const char* plane_name(uint8_t plane) {
    switch (plane) {
        case static_cast<uint8_t>(Plane::RT):
            return "rt";
        case static_cast<uint8_t>(Plane::CTL):
            return "ctl";
        case static_cast<uint8_t>(Plane::BEACON):
            return "beacon";
        default:
            return "unknown";
    }
}

const char* version_verdict_name(VersionVerdict verdict) {
    switch (verdict) {
        case VersionVerdict::OK:
            return "OK";
        case VersionVerdict::TOO_SHORT:
            return "TOO_SHORT";
        case VersionVerdict::NOT_OURS:
            return "NOT_OURS";
        case VersionVerdict::INCOMPATIBLE_MAJOR:
            return "INCOMPATIBLE_MAJOR";
    }
    return "UNKNOWN";
}

const char* header_status_name(HeaderStatus status) {
    switch (status) {
        case HeaderStatus::OK:
            return "OK";
        case HeaderStatus::TOO_SHORT:
            return "TOO_SHORT";
        case HeaderStatus::NOT_OURS:
            return "NOT_OURS";
        case HeaderStatus::INCOMPATIBLE_MAJOR:
            return "INCOMPATIBLE_MAJOR";
    }
    return "UNKNOWN";
}

VersionVerdict check_version_prefix(const uint8_t* data, std::size_t length,
                                    VersionPrefix& prefix_out) {
    prefix_out = VersionPrefix();

    if (data == nullptr || length < VERSION_PREFIX_BYTES) {
        return VersionVerdict::TOO_SHORT;
    }

    // Exactly three bytes. Nothing below reads data[3] or beyond, for any outcome: an
    // incompatible major means no later byte has an agreed meaning.
    prefix_out.magic = data[OFFSET_MAGIC];
    prefix_out.major = data[OFFSET_MAJOR];
    prefix_out.minor = data[OFFSET_MINOR];

    if (prefix_out.magic != NET_MAGIC) {
        return VersionVerdict::NOT_OURS;
    }
    if (prefix_out.major != PROTOCOL_MAJOR) {
        return VersionVerdict::INCOMPATIBLE_MAJOR;
    }
    return VersionVerdict::OK;
}

void serialize_net_header(const NetHeader& header, uint8_t* out) {
    if (out == nullptr) {
        return;
    }

    out[OFFSET_MAGIC] = header.magic;
    out[OFFSET_MAJOR] = header.major;
    out[OFFSET_MINOR] = header.minor;
    out[OFFSET_DST] = header.dst;
    out[OFFSET_SRC] = header.src;
    out[OFFSET_PLANE] = header.plane;

    out[OFFSET_EPOCH + 0] = static_cast<uint8_t>(header.epoch);
    out[OFFSET_EPOCH + 1] = static_cast<uint8_t>(header.epoch >> 8);

    out[OFFSET_COUNTER + 0] = static_cast<uint8_t>(header.counter);
    out[OFFSET_COUNTER + 1] = static_cast<uint8_t>(header.counter >> 8);
    out[OFFSET_COUNTER + 2] = static_cast<uint8_t>(header.counter >> 16);
    out[OFFSET_COUNTER + 3] = static_cast<uint8_t>(header.counter >> 24);
}

HeaderStatus parse_net_header(const uint8_t* data, std::size_t length, NetHeader& header_out) {
    header_out = NetHeader();

    VersionPrefix prefix;
    const VersionVerdict verdict = check_version_prefix(data, length, prefix);
    switch (verdict) {
        case VersionVerdict::TOO_SHORT:
            return HeaderStatus::TOO_SHORT;
        case VersionVerdict::NOT_OURS:
            return HeaderStatus::NOT_OURS;
        case VersionVerdict::INCOMPATIBLE_MAJOR:
            // Report the peer's versions, then stop. Bytes 3 onward are not read.
            header_out.magic = prefix.magic;
            header_out.major = prefix.major;
            header_out.minor = prefix.minor;
            return HeaderStatus::INCOMPATIBLE_MAJOR;
        case VersionVerdict::OK:
            break;
    }

    if (length < NET_HEADER_BYTES) {
        return HeaderStatus::TOO_SHORT;
    }

    header_out.magic = prefix.magic;
    header_out.major = prefix.major;
    header_out.minor = prefix.minor;
    header_out.dst = data[OFFSET_DST];
    header_out.src = data[OFFSET_SRC];
    header_out.plane = data[OFFSET_PLANE];

    header_out.epoch = static_cast<uint16_t>(static_cast<uint16_t>(data[OFFSET_EPOCH + 0]) |
                                             (static_cast<uint16_t>(data[OFFSET_EPOCH + 1]) << 8));

    header_out.counter = static_cast<uint32_t>(data[OFFSET_COUNTER + 0]) |
                         (static_cast<uint32_t>(data[OFFSET_COUNTER + 1]) << 8) |
                         (static_cast<uint32_t>(data[OFFSET_COUNTER + 2]) << 16) |
                         (static_cast<uint32_t>(data[OFFSET_COUNTER + 3]) << 24);

    return HeaderStatus::OK;
}

}  // namespace wire
}  // namespace obduck
