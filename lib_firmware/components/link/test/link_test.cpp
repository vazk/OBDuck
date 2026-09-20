#include "obduck/link/link.hpp"

#include "obduck_test.hpp"

#include <cstring>
#include <string>

namespace {

using obduck::link::Address;
using obduck::link::Frame;
using obduck::link::Status;

OBDUCK_TEST(broadcast_address_is_recognised) {
    OBDUCK_CHECK(obduck::link::is_broadcast(obduck::link::ADDRESS_BROADCAST));
}

OBDUCK_TEST(unicast_address_is_not_broadcast) {
    const Address hub_address = {{0x24, 0x6f, 0x28, 0x01, 0x02, 0x03}};
    OBDUCK_CHECK(!obduck::link::is_broadcast(hub_address));
}

OBDUCK_TEST(every_status_has_a_distinct_name) {
    const Status all_statuses[] = {Status::OK,        Status::NOT_STARTED,
                                   Status::PAYLOAD_TOO_LARGE, Status::QUEUE_FULL,
                                   Status::UNKNOWN_PEER,      Status::INVALID_ARGUMENT};

    for (const Status outer : all_statuses) {
        const std::string outer_name = obduck::link::status_name(outer);
        OBDUCK_CHECK(outer_name != "UNRECOGNISED_STATUS");

        for (const Status inner : all_statuses) {
            if (outer == inner) {
                continue;
            }

            OBDUCK_CHECK(outer_name != std::string(obduck::link::status_name(inner)));
        }
    }
}

OBDUCK_TEST(frame_default_is_empty_and_zeroed) {
    const Frame frame = {};

    OBDUCK_CHECK_EQ(frame.length, static_cast<std::size_t>(0));

    for (std::size_t index = 0; index < obduck::link::LINK_ADDRESS_BYTES; index = index + 1) {
        OBDUCK_CHECK_EQ(static_cast<int>(frame.source[index]), 0);
        OBDUCK_CHECK_EQ(static_cast<int>(frame.destination[index]), 0);
    }

    for (std::size_t index = 0; index < obduck::link::LINK_MAX_PAYLOAD_BYTES; index = index + 1) {
        OBDUCK_CHECK_EQ(static_cast<int>(frame.payload[index]), 0);
    }
}

OBDUCK_TEST(link_mtu_matches_the_tightest_link) {
    // ESP-NOW v1 caps a vendor-specific element payload at 250 bytes. If this ever changes,
    // every transport bound above the link layer needs to be re-measured, so the number is
    // asserted rather than assumed.
    OBDUCK_CHECK_EQ(obduck::link::LINK_MAX_PAYLOAD_BYTES, static_cast<std::size_t>(250));
    OBDUCK_CHECK_EQ(obduck::link::LINK_ADDRESS_BYTES, static_cast<std::size_t>(6));
}

}  // namespace
