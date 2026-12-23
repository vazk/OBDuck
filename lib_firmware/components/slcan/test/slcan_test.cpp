// LAWICEL SLCAN over can::Bus. The fake controller underneath records what the session
// made the hardware do, so the safety tests check that nothing reached the controller, not
// only that the tool was told BELL.

#include "obduck/slcan/slcan.hpp"

#include "obduck/can/fake_controller.hpp"

#include "obduck_test.hpp"

#include <cstring>
#include <string>

using obduck::can::Bitrate;
using obduck::can::Bus;
using obduck::can::Frame;
using obduck::can::Gates;
using obduck::can::Mode;
using obduck::can::ModeChange;
using obduck::can::testing::FakeController;
using obduck::slcan::Identity;
using obduck::slcan::MAX_COMMAND_BYTES;
using obduck::slcan::MAX_LINE_BYTES;
using obduck::slcan::Session;
using obduck::slcan::format_frame;

namespace {

const std::string BELL = "\a";
const std::string CR = "\r";

void append_output(void* context, const uint8_t* bytes, std::size_t length) {
    std::string* output = static_cast<std::string*>(context);
    output->append(reinterpret_cast<const char*>(bytes), length);
}

// One session over one fake controller, with everything it wrote collected as a string.
struct Rig {
    Rig() : bus(controller), session(bus, identity(), append_output, &output) {
    }

    static Identity identity() {
        Identity id;
        id.hardware_version = 0x01;
        id.software_version = 0x02;
        id.serial_number = 0xBEEF;
        return id;
    }

    // Sends one command and returns only what that command produced.
    std::string send(const std::string& text) {
        output.clear();
        session.receive_bytes(reinterpret_cast<const uint8_t*>(text.data()), text.size());
        return output;
    }

    FakeController controller;
    Bus bus;
    std::string output;
    Session session;
};

Gates gate_on_unrestricted() {
    Gates gates;
    gates.tx_gate_enabled = true;
    gates.unrestricted_permitted = true;
    return gates;
}

Gates gate_on() {
    Gates gates;
    gates.tx_gate_enabled = true;
    return gates;
}

std::string formatted(const Frame& frame, bool with_timestamp, uint32_t timestamp_ms) {
    uint8_t line[MAX_LINE_BYTES] = {};
    const std::size_t length = format_frame(frame, with_timestamp, timestamp_ms, line);
    return std::string(reinterpret_cast<const char*>(line), length);
}

}  // namespace

OBDUCK_TEST(the_version_query_answers_in_the_form_the_console_probe_classifies_as_slcan) {
    Rig rig;
    // app_console/src/serial/slcan_identification.ts expects `V`, four hex digits, CR.
    OBDUCK_CHECK_EQ(rig.send("V\r"), std::string("V0102\r"));
    OBDUCK_CHECK_EQ(rig.send("N\r"), std::string("NBEEF\r"));
    OBDUCK_CHECK(rig.controller.start_calls.empty());
}

OBDUCK_TEST(setting_a_bitrate_and_opening_starts_the_controller_listen_only_in_mode_zero) {
    Rig rig;
    OBDUCK_CHECK_EQ(rig.send("S6\r"), CR);
    OBDUCK_CHECK_EQ(rig.send("O\r"), CR);
    OBDUCK_CHECK_EQ(rig.controller.start_calls.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK(rig.controller.start_calls[0].bitrate == Bitrate::KBIT_500);
    OBDUCK_CHECK(rig.controller.start_calls[0].listen_only);
}

OBDUCK_TEST(every_s_digit_maps_to_its_lawicel_rate_and_others_are_refused) {
    const Bitrate expected[] = {Bitrate::KBIT_10,  Bitrate::KBIT_20,  Bitrate::KBIT_50,
                                Bitrate::KBIT_100, Bitrate::KBIT_125, Bitrate::KBIT_250,
                                Bitrate::KBIT_500, Bitrate::KBIT_800, Bitrate::MBIT_1};
    for (int digit = 0; digit <= 8; digit = digit + 1) {
        Rig rig;
        const std::string command = std::string("S") + static_cast<char>('0' + digit) + "\r";
        OBDUCK_CHECK_EQ(rig.send(command), CR);
        OBDUCK_CHECK(rig.bus.bitrate() == expected[digit]);
    }
    Rig rig;
    OBDUCK_CHECK_EQ(rig.send("S9\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("S\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("S66\r"), BELL);
    OBDUCK_CHECK(!rig.bus.has_bitrate());
}

OBDUCK_TEST(opening_without_a_bitrate_is_refused) {
    Rig rig;
    OBDUCK_CHECK_EQ(rig.send("O\r"), BELL);
    OBDUCK_CHECK(rig.controller.start_calls.empty());
}

OBDUCK_TEST(the_bitrate_cannot_change_while_the_channel_is_open) {
    Rig rig;
    rig.send("S6\r");
    rig.send("O\r");
    OBDUCK_CHECK_EQ(rig.send("S5\r"), BELL);
    OBDUCK_CHECK(rig.bus.bitrate() == Bitrate::KBIT_500);
    OBDUCK_CHECK_EQ(rig.send("O\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("C\r"), CR);
    OBDUCK_CHECK_EQ(rig.send("S5\r"), CR);
}

OBDUCK_TEST(in_mode_zero_every_transmit_command_is_refused_and_reaches_no_controller) {
    Rig rig;
    rig.send("S6\r");
    rig.send("O\r");
    OBDUCK_CHECK_EQ(rig.send("t7DF80201050000000000\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("t1230\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("T18DB33F180201050000000000\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("r1230\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("R123456780\r"), BELL);
    OBDUCK_CHECK(rig.controller.transmitted.empty());
    OBDUCK_CHECK_EQ(rig.session.refused_transmit_count(), static_cast<uint32_t>(5));
}

OBDUCK_TEST(transmit_on_a_closed_channel_is_refused) {
    Rig rig;
    OBDUCK_CHECK(rig.bus.request_mode(Mode::UNRESTRICTED, gate_on_unrestricted()) ==
                 ModeChange::CHANGED);
    OBDUCK_CHECK_EQ(rig.send("t1230\r"), BELL);
    OBDUCK_CHECK(rig.controller.transmitted.empty());
}

OBDUCK_TEST(in_mode_two_frames_are_sent_and_acknowledged_by_kind) {
    Rig rig;
    OBDUCK_CHECK(rig.bus.request_mode(Mode::UNRESTRICTED, gate_on_unrestricted()) ==
                 ModeChange::CHANGED);
    rig.send("S6\r");
    rig.send("O\r");
    OBDUCK_CHECK(!rig.controller.start_calls[0].listen_only);

    OBDUCK_CHECK_EQ(rig.send("t12320A0B\r"), std::string("z\r"));
    OBDUCK_CHECK_EQ(rig.send("T1ABCDEF31FF\r"), std::string("Z\r"));
    OBDUCK_CHECK_EQ(rig.send("r7FF8\r"), std::string("z\r"));
    OBDUCK_CHECK_EQ(rig.send("R1FFFFFFF0\r"), std::string("Z\r"));
    OBDUCK_CHECK_EQ(rig.controller.transmitted.size(), static_cast<std::size_t>(4));

    const Frame& standard = rig.controller.transmitted[0];
    OBDUCK_CHECK_EQ(standard.id, static_cast<uint32_t>(0x123));
    OBDUCK_CHECK(!standard.extended);
    OBDUCK_CHECK(!standard.remote);
    OBDUCK_CHECK_EQ(static_cast<int>(standard.dlc), 2);
    OBDUCK_CHECK_EQ(static_cast<int>(standard.data[0]), 0x0A);
    OBDUCK_CHECK_EQ(static_cast<int>(standard.data[1]), 0x0B);

    const Frame& extended = rig.controller.transmitted[1];
    OBDUCK_CHECK_EQ(extended.id, static_cast<uint32_t>(0x1ABCDEF3));
    OBDUCK_CHECK(extended.extended);
    OBDUCK_CHECK_EQ(static_cast<int>(extended.dlc), 1);
    OBDUCK_CHECK_EQ(static_cast<int>(extended.data[0]), 0xFF);

    OBDUCK_CHECK(rig.controller.transmitted[2].remote);
    OBDUCK_CHECK_EQ(static_cast<int>(rig.controller.transmitted[2].dlc), 8);
    OBDUCK_CHECK(rig.controller.transmitted[3].remote);
    OBDUCK_CHECK(rig.controller.transmitted[3].extended);
    OBDUCK_CHECK_EQ(rig.controller.transmit_while_muted, static_cast<std::size_t>(0));
}

OBDUCK_TEST(in_mode_one_only_diagnostic_requests_leave_through_slcan) {
    Rig rig;
    OBDUCK_CHECK(rig.bus.request_mode(Mode::DIAGNOSTIC, gate_on()) == ModeChange::CHANGED);
    rig.send("S6\r");
    rig.send("O\r");
    OBDUCK_CHECK_EQ(rig.send("t7DF80201050000000000\r"), std::string("z\r"));
    OBDUCK_CHECK_EQ(rig.send("t12320A0B\r"), BELL);
    OBDUCK_CHECK_EQ(rig.controller.transmitted.size(), static_cast<std::size_t>(1));
}

OBDUCK_TEST(a_listen_only_open_refuses_transmit_even_in_mode_two) {
    Rig rig;
    OBDUCK_CHECK(rig.bus.request_mode(Mode::UNRESTRICTED, gate_on_unrestricted()) ==
                 ModeChange::CHANGED);
    rig.send("S6\r");
    OBDUCK_CHECK_EQ(rig.send("L\r"), CR);
    OBDUCK_CHECK(rig.controller.start_calls[0].listen_only);
    OBDUCK_CHECK_EQ(rig.send("t1230\r"), BELL);
    OBDUCK_CHECK(rig.controller.transmitted.empty());
}

OBDUCK_TEST(malformed_transmit_commands_are_refused_without_reaching_the_bus) {
    Rig rig;
    OBDUCK_CHECK(rig.bus.request_mode(Mode::UNRESTRICTED, gate_on_unrestricted()) ==
                 ModeChange::CHANGED);
    rig.send("S6\r");
    rig.send("O\r");
    // Standard ID above 0x7FF.
    OBDUCK_CHECK_EQ(rig.send("t8000\r"), BELL);
    // Extended ID above 29 bits.
    OBDUCK_CHECK_EQ(rig.send("T200000000\r"), BELL);
    // DLC 9.
    OBDUCK_CHECK_EQ(rig.send("t1239000000000000000000\r"), BELL);
    // Fewer data digits than the DLC says, and more.
    OBDUCK_CHECK_EQ(rig.send("t12320A\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("t12310A0B\r"), BELL);
    // Not hex.
    OBDUCK_CHECK_EQ(rig.send("t12G0\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("t1231ZZ\r"), BELL);
    // Too short to hold an ID and a DLC.
    OBDUCK_CHECK_EQ(rig.send("t12\r"), BELL);
    // Data on a remote frame.
    OBDUCK_CHECK_EQ(rig.send("r123100\r"), BELL);
    OBDUCK_CHECK(rig.controller.transmitted.empty());
}

OBDUCK_TEST(lowercase_hex_is_accepted_on_input) {
    Rig rig;
    OBDUCK_CHECK(rig.bus.request_mode(Mode::UNRESTRICTED, gate_on_unrestricted()) ==
                 ModeChange::CHANGED);
    rig.send("S6\r");
    rig.send("O\r");
    OBDUCK_CHECK_EQ(rig.send("t7df1ab\r"), std::string("z\r"));
    OBDUCK_CHECK_EQ(rig.controller.transmitted[0].id, static_cast<uint32_t>(0x7DF));
    OBDUCK_CHECK_EQ(static_cast<int>(rig.controller.transmitted[0].data[0]), 0xAB);
}

OBDUCK_TEST(unsupported_commands_answer_bell_rather_than_pretending) {
    Rig rig;
    OBDUCK_CHECK_EQ(rig.send("s031C\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("M00000000\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("mFFFFFFFF\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("A\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("Q1\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("X1\r"), BELL);
    OBDUCK_CHECK_EQ(rig.send("?\r"), BELL);
    OBDUCK_CHECK(rig.controller.start_calls.empty());
}

OBDUCK_TEST(a_command_split_across_reads_is_reassembled) {
    Rig rig;
    std::string output;
    output += rig.send("S");
    output += rig.send("6");
    OBDUCK_CHECK(output.empty());
    OBDUCK_CHECK_EQ(rig.send("\r"), CR);
    OBDUCK_CHECK(rig.bus.has_bitrate());
}

OBDUCK_TEST(several_commands_in_one_read_each_answer_in_order) {
    Rig rig;
    OBDUCK_CHECK_EQ(rig.send("S6\rO\rV\r"), std::string("\r\rV0102\r"));
    OBDUCK_CHECK(rig.bus.is_open());
}

OBDUCK_TEST(line_feeds_and_empty_lines_are_ignored) {
    Rig rig;
    OBDUCK_CHECK_EQ(rig.send("\r\r\n"), std::string());
    OBDUCK_CHECK_EQ(rig.send("V\r\n"), std::string("V0102\r"));
}

OBDUCK_TEST(an_overlong_line_is_discarded_to_its_cr_and_answered_once_with_bell) {
    Rig rig;
    const std::string longest(MAX_COMMAND_BYTES, 'x');
    // Exactly the limit is a command, not an overflow: it is executed, and `x` is unknown.
    OBDUCK_CHECK_EQ(rig.send(longest + "\r"), BELL);

    const std::string too_long = std::string("S6") + std::string(MAX_COMMAND_BYTES, '0');
    OBDUCK_CHECK_EQ(rig.send(too_long), std::string());
    OBDUCK_CHECK_EQ(rig.send("\r"), BELL);
    OBDUCK_CHECK(!rig.bus.has_bitrate());
    // The next command is parsed from a clean buffer.
    OBDUCK_CHECK_EQ(rig.send("V\r"), std::string("V0102\r"));
}

OBDUCK_TEST(the_longest_valid_transmit_command_fits_the_command_buffer) {
    Rig rig;
    OBDUCK_CHECK(rig.bus.request_mode(Mode::UNRESTRICTED, gate_on_unrestricted()) ==
                 ModeChange::CHANGED);
    rig.send("S6\r");
    rig.send("O\r");
    const std::string longest = "T1FFFFFFF80011223344556677";
    OBDUCK_CHECK_EQ(longest.size(), MAX_COMMAND_BYTES);
    OBDUCK_CHECK_EQ(rig.send(longest + "\r"), std::string("Z\r"));
}

OBDUCK_TEST(received_frames_reach_the_tool_only_while_the_channel_is_open) {
    Rig rig;
    Frame frame;
    frame.id = 0x0D1;
    frame.dlc = 2;
    frame.data[0] = 0x12;
    frame.data[1] = 0x34;

    rig.output.clear();
    rig.session.deliver_frame(frame, 0);
    OBDUCK_CHECK(rig.output.empty());

    rig.send("S6\r");
    rig.send("O\r");
    rig.output.clear();
    rig.session.deliver_frame(frame, 0);
    OBDUCK_CHECK_EQ(rig.output, std::string("t0D121234\r"));

    rig.send("C\r");
    rig.output.clear();
    rig.session.deliver_frame(frame, 0);
    OBDUCK_CHECK(rig.output.empty());
}

OBDUCK_TEST(timestamps_are_appended_when_enabled_and_wrap_at_sixty_seconds) {
    Rig rig;
    OBDUCK_CHECK_EQ(rig.send("Z1\r"), CR);
    OBDUCK_CHECK(rig.session.timestamps_enabled());
    rig.send("S6\r");
    rig.send("O\r");

    Frame frame;
    frame.id = 0x123;
    frame.dlc = 0;
    rig.output.clear();
    rig.session.deliver_frame(frame, 60000 + 0x1234);
    OBDUCK_CHECK_EQ(rig.output, std::string("t12301234\r"));

    OBDUCK_CHECK_EQ(rig.send("Z0\r"), CR);
    rig.output.clear();
    rig.session.deliver_frame(frame, 5);
    OBDUCK_CHECK_EQ(rig.output, std::string("t1230\r"));
    OBDUCK_CHECK_EQ(rig.send("Z2\r"), BELL);
}

OBDUCK_TEST(frames_of_every_kind_format_as_lawicel_lines) {
    Frame standard;
    standard.id = 0x7E8;
    standard.dlc = 8;
    const uint8_t bytes[] = {0x04, 0x41, 0x0C, 0x1A, 0xF8, 0x00, 0x00, 0x00};
    std::memcpy(standard.data.data(), bytes, sizeof(bytes));
    OBDUCK_CHECK_EQ(formatted(standard, false, 0), std::string("t7E8804410C1AF8000000\r"));

    Frame extended;
    extended.id = 0x18DAF110;
    extended.extended = true;
    extended.dlc = 1;
    extended.data[0] = 0x7F;
    OBDUCK_CHECK_EQ(formatted(extended, false, 0), std::string("T18DAF11017F\r"));

    Frame remote;
    remote.id = 0x001;
    remote.remote = true;
    remote.dlc = 4;
    OBDUCK_CHECK_EQ(formatted(remote, false, 0), std::string("r0014\r"));

    Frame extended_remote = remote;
    extended_remote.extended = true;
    OBDUCK_CHECK_EQ(formatted(extended_remote, true, 59999), std::string("R000000014EA5F\r"));

    Frame invalid;
    invalid.dlc = 9;
    OBDUCK_CHECK_EQ(formatted(invalid, false, 0), std::string());
}

OBDUCK_TEST(the_longest_formatted_line_fits_max_line_bytes) {
    Frame frame;
    frame.id = 0x1FFFFFFF;
    frame.extended = true;
    frame.dlc = 8;
    OBDUCK_CHECK_EQ(formatted(frame, true, 59999).size(), MAX_LINE_BYTES);
}

OBDUCK_TEST(status_flags_report_controller_state_and_a_sticky_overrun) {
    Rig rig;
    OBDUCK_CHECK_EQ(rig.send("F\r"), BELL);
    rig.send("S6\r");
    rig.send("O\r");
    OBDUCK_CHECK_EQ(rig.send("F\r"), std::string("F00\r"));

    rig.controller.status_value.error_warning = true;
    rig.controller.status_value.error_passive = true;
    rig.session.note_receive_overrun();
    OBDUCK_CHECK_EQ(rig.send("F\r"), std::string("F2C\r"));
    // The overrun is reported once; the controller's state is reported while it lasts.
    OBDUCK_CHECK_EQ(rig.send("F\r"), std::string("F24\r"));

    rig.controller.status_value = obduck::can::ControllerStatus();
    rig.controller.status_value.bus_off = true;
    OBDUCK_CHECK_EQ(rig.send("F\r"), std::string("F80\r"));
}

OBDUCK_TEST(close_always_answers_and_stops_the_controller) {
    Rig rig;
    OBDUCK_CHECK_EQ(rig.send("C\r"), CR);
    rig.send("S6\r");
    rig.send("O\r");
    OBDUCK_CHECK(rig.controller.started);
    OBDUCK_CHECK_EQ(rig.send("C\r"), CR);
    OBDUCK_CHECK(!rig.controller.started);
    OBDUCK_CHECK(!rig.bus.is_open());
}
