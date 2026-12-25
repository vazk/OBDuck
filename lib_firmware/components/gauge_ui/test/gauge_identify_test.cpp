// IdentifyGauge's pattern (D-094, docs/17-mvp-usb-protocol.md § IdentifyGauge): how long it
// shows, that 0 ends it and a repeat only moves the deadline, across the millisecond clock's
// wrap, and the code it shows.

#include "obduck/gauge_ui/identify.hpp"
#include "obduck_test.hpp"

#include <cstring>
#include <string>

using obduck::gauge_ui::IDENTIFY_CODE_CHARS;
using obduck::gauge_ui::IdentifyWindow;
using obduck::gauge_ui::MAX_IDENTIFY_MS;
using obduck::gauge_ui::identify_code;

OBDUCK_TEST(nothing_shows_before_a_request) {
    IdentifyWindow window;
    OBDUCK_CHECK(!window.showing(0));
    OBDUCK_CHECK(!window.showing(123456));
}

OBDUCK_TEST(a_request_shows_until_its_deadline_and_not_at_it) {
    IdentifyWindow window;
    OBDUCK_CHECK_EQ(window.request(5000, 1000), static_cast<uint32_t>(5000));
    OBDUCK_CHECK(window.showing(1000));
    OBDUCK_CHECK(window.showing(5999));
    OBDUCK_CHECK(!window.showing(6000));
    OBDUCK_CHECK(!window.showing(9000));
}

OBDUCK_TEST(a_request_over_thirty_seconds_is_clamped) {
    IdentifyWindow window;
    OBDUCK_CHECK_EQ(window.request(0xFFFFFFFFu, 0), MAX_IDENTIFY_MS);
    OBDUCK_CHECK(window.showing(MAX_IDENTIFY_MS - 1));
    OBDUCK_CHECK(!window.showing(MAX_IDENTIFY_MS));
}

OBDUCK_TEST(zero_ends_the_pattern_at_once) {
    IdentifyWindow window;
    window.request(30000, 100);
    OBDUCK_CHECK_EQ(window.request(0, 200), static_cast<uint32_t>(0));
    OBDUCK_CHECK(!window.showing(200));
    // Ending what is not showing is no error.
    OBDUCK_CHECK_EQ(window.request(0, 300), static_cast<uint32_t>(0));
    OBDUCK_CHECK(!window.showing(300));
}

OBDUCK_TEST(a_repeat_only_moves_the_deadline) {
    IdentifyWindow window;
    window.request(10000, 0);
    window.request(10000, 8000);
    OBDUCK_CHECK(window.showing(17999));
    OBDUCK_CHECK(!window.showing(18000));
    // A shorter repeat moves it earlier: the newest request decides.
    window.request(1000, 9000);
    OBDUCK_CHECK(!window.showing(10000));
}

OBDUCK_TEST(the_window_is_right_across_the_clock_wrap) {
    IdentifyWindow window;
    const uint32_t now = 0xFFFFFF00u;
    window.request(5000, now);
    OBDUCK_CHECK(window.showing(now));
    OBDUCK_CHECK(window.showing(now + 4999u));   // wrapped past zero
    OBDUCK_CHECK(!window.showing(now + 5000u));
}

OBDUCK_TEST(an_expired_deadline_never_shows_again_half_a_clock_later) {
    // The signed difference is right only within 2^31 ms. A deadline left in place after it
    // passed reads as ahead again about 24.9 days later, so the first expiry seen clears it.
    IdentifyWindow window;
    const uint32_t requested = 1000;
    window.request(MAX_IDENTIFY_MS, requested);
    OBDUCK_CHECK(!window.showing(requested + MAX_IDENTIFY_MS));
    OBDUCK_CHECK(!window.showing(requested + 0x80000000u + 30001u));
    OBDUCK_CHECK(!window.showing(requested + 0x80000000u + 30001u + 5000u));
    // A request after it starts a window of its own.
    window.request(2000, requested + 0x80000000u + 40000u);
    OBDUCK_CHECK(window.showing(requested + 0x80000000u + 41000u));
}

OBDUCK_TEST(a_deadline_that_lands_on_zero_still_shows) {
    // Zero is the word for "off"; a request whose deadline is exactly zero must not read as one.
    IdentifyWindow window;
    window.request(1000, 0xFFFFFFFFu - 999u);
    OBDUCK_CHECK(window.showing(0xFFFFFFFFu));
}

OBDUCK_TEST(the_code_is_the_stable_ids_first_eight_hex_digits) {
    const uint8_t device_id[16] = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
                                   0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF};
    const uint8_t mac[6] = {0x24, 0x6F, 0x28, 0xAB, 0xCD, 0xEF};
    char code[IDENTIFY_CODE_CHARS + 1] = {};
    OBDUCK_CHECK(identify_code(device_id, sizeof(device_id), mac, sizeof(mac), code, sizeof(code)));
    OBDUCK_CHECK_EQ(std::string(code), std::string("c0c1c2c3"));
}

OBDUCK_TEST(without_a_stable_id_the_code_is_the_macs_last_six_hex_digits) {
    const uint8_t mac[6] = {0x24, 0x6F, 0x28, 0xAB, 0xCD, 0xEF};
    char code[IDENTIFY_CODE_CHARS + 1] = {};
    OBDUCK_CHECK(identify_code(nullptr, 0, mac, sizeof(mac), code, sizeof(code)));
    OBDUCK_CHECK_EQ(std::string(code), std::string("abcdef"));
}

OBDUCK_TEST(no_identity_or_no_room_gives_no_code) {
    char code[IDENTIFY_CODE_CHARS + 1] = {'x'};
    OBDUCK_CHECK(!identify_code(nullptr, 0, nullptr, 0, code, sizeof(code)));
    OBDUCK_CHECK_EQ(std::string(code), std::string(""));
    const uint8_t device_id[16] = {1};
    char small[IDENTIFY_CODE_CHARS] = {};
    OBDUCK_CHECK(!identify_code(device_id, sizeof(device_id), nullptr, 0, small, sizeof(small)));
}
