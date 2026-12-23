// The Bus: the mode ladder, the channel and the controller kept consistent. The fake
// controller records what it was told, so these tests check the hardware-facing calls and
// not only the results.

#include "obduck/can/bus.hpp"
#include "obduck/can/fake_controller.hpp"

#include "obduck_test.hpp"

using obduck::can::Bitrate;
using obduck::can::Bus;
using obduck::can::ControllerTransmit;
using obduck::can::Frame;
using obduck::can::Gates;
using obduck::can::Mode;
using obduck::can::ModeChange;
using obduck::can::OpenResult;
using obduck::can::TransmitResult;
using obduck::can::testing::FakeController;

namespace {

Gates gate_on() {
    Gates gates;
    gates.tx_gate_enabled = true;
    return gates;
}

Gates gate_on_unrestricted() {
    Gates gates;
    gates.tx_gate_enabled = true;
    gates.unrestricted_permitted = true;
    return gates;
}

Frame frame_to(uint32_t id) {
    Frame frame;
    frame.id = id;
    frame.dlc = 2;
    frame.data[0] = 0x01;
    frame.data[1] = 0x0C;
    return frame;
}

}  // namespace

OBDUCK_TEST(a_new_bus_is_closed_in_listen_only_and_has_not_touched_the_controller) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.mode() == Mode::LISTEN_ONLY);
    OBDUCK_CHECK(!bus.is_open());
    OBDUCK_CHECK(!bus.has_bitrate());
    OBDUCK_CHECK(controller.start_calls.empty());
}

OBDUCK_TEST(opening_needs_a_bitrate) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.open(false) == OpenResult::NO_BITRATE);
    OBDUCK_CHECK(controller.start_calls.empty());

    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_500));
    OBDUCK_CHECK(bus.open(false) == OpenResult::OPENED);
    OBDUCK_CHECK_EQ(controller.start_calls.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK(controller.start_calls[0].bitrate == Bitrate::KBIT_500);
}

OBDUCK_TEST(a_normal_open_in_mode_zero_starts_the_controller_listen_only) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_500));
    OBDUCK_CHECK(bus.open(false) == OpenResult::OPENED);
    OBDUCK_CHECK(controller.start_calls[0].listen_only);
    OBDUCK_CHECK(bus.is_listen_only());
}

OBDUCK_TEST(mode_zero_refuses_every_transmit_before_the_controller) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_500));
    OBDUCK_CHECK(bus.open(false) == OpenResult::OPENED);

    OBDUCK_CHECK(bus.transmit(frame_to(0x7DF)) == TransmitResult::LISTEN_ONLY);
    OBDUCK_CHECK(bus.transmit(frame_to(0x123)) == TransmitResult::LISTEN_ONLY);
    OBDUCK_CHECK(controller.transmitted.empty());
}

OBDUCK_TEST(a_closed_channel_refuses_transmit) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.request_mode(Mode::DIAGNOSTIC, gate_on()) == ModeChange::CHANGED);
    OBDUCK_CHECK(bus.transmit(frame_to(0x7DF)) == TransmitResult::CHANNEL_CLOSED);
    OBDUCK_CHECK(controller.transmitted.empty());
}

OBDUCK_TEST(diagnostic_mode_sends_requests_and_refuses_other_ids) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.request_mode(Mode::DIAGNOSTIC, gate_on()) == ModeChange::CHANGED);
    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_500));
    OBDUCK_CHECK(bus.open(false) == OpenResult::OPENED);
    OBDUCK_CHECK(!controller.start_calls[0].listen_only);

    OBDUCK_CHECK(bus.transmit(frame_to(0x7DF)) == TransmitResult::QUEUED);
    OBDUCK_CHECK(bus.transmit(frame_to(0x123)) == TransmitResult::NOT_PERMITTED_IN_MODE);
    OBDUCK_CHECK_EQ(controller.transmitted.size(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(controller.transmitted[0].id, static_cast<uint32_t>(0x7DF));
    OBDUCK_CHECK_EQ(controller.transmit_while_muted, static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_listen_only_channel_stays_listen_only_in_a_transmitting_mode) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.request_mode(Mode::UNRESTRICTED, gate_on_unrestricted()) == ModeChange::CHANGED);
    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_500));
    OBDUCK_CHECK(bus.open(true) == OpenResult::OPENED);
    OBDUCK_CHECK(controller.start_calls[0].listen_only);
    OBDUCK_CHECK(bus.transmit(frame_to(0x123)) == TransmitResult::LISTEN_ONLY);
    OBDUCK_CHECK(controller.transmitted.empty());
}

OBDUCK_TEST(entering_a_transmitting_mode_while_open_restarts_the_controller) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_500));
    OBDUCK_CHECK(bus.open(false) == OpenResult::OPENED);
    OBDUCK_CHECK(bus.request_mode(Mode::DIAGNOSTIC, gate_on()) == ModeChange::CHANGED);

    OBDUCK_CHECK_EQ(controller.start_calls.size(), static_cast<std::size_t>(2));
    OBDUCK_CHECK(!controller.start_calls[1].listen_only);
    OBDUCK_CHECK(bus.is_open());
    OBDUCK_CHECK(!bus.is_listen_only());
    OBDUCK_CHECK_EQ(controller.start_while_started, static_cast<std::size_t>(0));
}

OBDUCK_TEST(switching_the_gate_off_while_open_mutes_the_controller) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.request_mode(Mode::DIAGNOSTIC, gate_on()) == ModeChange::CHANGED);
    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_500));
    OBDUCK_CHECK(bus.open(false) == OpenResult::OPENED);

    OBDUCK_CHECK(bus.reconcile_gates(Gates()));
    OBDUCK_CHECK(bus.mode() == Mode::LISTEN_ONLY);
    OBDUCK_CHECK(controller.start_calls.back().listen_only);
    OBDUCK_CHECK(bus.is_listen_only());
    OBDUCK_CHECK_EQ(controller.start_while_started, static_cast<std::size_t>(0));
    OBDUCK_CHECK(bus.transmit(frame_to(0x7DF)) == TransmitResult::LISTEN_ONLY);
    OBDUCK_CHECK(controller.transmitted.empty());
}

OBDUCK_TEST(a_failed_restart_into_listen_only_closes_the_channel_and_keeps_mode_zero) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.request_mode(Mode::DIAGNOSTIC, gate_on()) == ModeChange::CHANGED);
    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_500));
    OBDUCK_CHECK(bus.open(false) == OpenResult::OPENED);

    controller.fail_next_start = true;
    OBDUCK_CHECK(bus.request_mode(Mode::LISTEN_ONLY, Gates()) == ModeChange::CHANGED);
    OBDUCK_CHECK(bus.mode() == Mode::LISTEN_ONLY);
    OBDUCK_CHECK(!bus.is_open());
    OBDUCK_CHECK(!controller.started);
    OBDUCK_CHECK(bus.transmit(frame_to(0x7DF)) == TransmitResult::CHANNEL_CLOSED);
}

OBDUCK_TEST(a_controller_that_refuses_to_start_leaves_the_channel_closed) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_500));
    controller.fail_next_start = true;
    OBDUCK_CHECK(bus.open(false) == OpenResult::CONTROLLER_FAULT);
    OBDUCK_CHECK(!bus.is_open());
    OBDUCK_CHECK(!controller.started);
}

OBDUCK_TEST(the_bitrate_cannot_change_while_open) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_500));
    OBDUCK_CHECK(bus.open(false) == OpenResult::OPENED);
    OBDUCK_CHECK(!bus.set_bitrate(Bitrate::KBIT_250));
    OBDUCK_CHECK(bus.bitrate() == Bitrate::KBIT_500);
    OBDUCK_CHECK(bus.open(false) == OpenResult::ALREADY_OPEN);

    bus.close();
    OBDUCK_CHECK(!controller.started);
    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_250));
}

OBDUCK_TEST(controller_queue_results_reach_the_caller) {
    FakeController controller;
    Bus bus(controller);
    OBDUCK_CHECK(bus.request_mode(Mode::UNRESTRICTED, gate_on_unrestricted()) == ModeChange::CHANGED);
    OBDUCK_CHECK(bus.set_bitrate(Bitrate::KBIT_500));
    OBDUCK_CHECK(bus.open(false) == OpenResult::OPENED);

    controller.next_transmit = ControllerTransmit::QUEUE_FULL;
    OBDUCK_CHECK(bus.transmit(frame_to(0x123)) == TransmitResult::QUEUE_FULL);
    controller.next_transmit = ControllerTransmit::FAULT;
    OBDUCK_CHECK(bus.transmit(frame_to(0x123)) == TransmitResult::CONTROLLER_FAULT);

    Frame invalid = frame_to(0x123);
    invalid.dlc = 9;
    const std::size_t before = controller.transmitted.size();
    OBDUCK_CHECK(bus.transmit(invalid) == TransmitResult::INVALID_FRAME);
    OBDUCK_CHECK_EQ(controller.transmitted.size(), before);
}
