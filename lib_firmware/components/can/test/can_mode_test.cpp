// docs/15-can-modes.md: the mode ladder, the diagnostic allowlist, and the transmit policy.

#include "obduck/can/mode.hpp"

#include "obduck_test.hpp"

using obduck::can::Frame;
using obduck::can::Gates;
using obduck::can::Mode;
using obduck::can::ModeChange;
using obduck::can::ModeLadder;
using obduck::can::is_diagnostic_request_id;
using obduck::can::mode_from_wire_value;
using obduck::can::mode_requires_listen_only;
using obduck::can::transmit_permitted;

namespace {

Gates gate_off() {
    return Gates();
}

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

Frame standard_frame(uint32_t id) {
    Frame frame;
    frame.id = id;
    frame.dlc = 8;
    return frame;
}

Frame extended_frame(uint32_t id) {
    Frame frame;
    frame.id = id;
    frame.extended = true;
    frame.dlc = 8;
    return frame;
}

}  // namespace

OBDUCK_TEST(a_new_ladder_is_in_listen_only) {
    ModeLadder ladder;
    OBDUCK_CHECK(ladder.mode() == Mode::LISTEN_ONLY);
    OBDUCK_CHECK(mode_requires_listen_only(ladder.mode()));
}

OBDUCK_TEST(no_transmitting_mode_is_entered_while_the_tx_gate_is_disabled) {
    ModeLadder ladder;
    OBDUCK_CHECK(ladder.request(Mode::DIAGNOSTIC, gate_off()) == ModeChange::REFUSED_TX_GATE_DISABLED);
    OBDUCK_CHECK(ladder.mode() == Mode::LISTEN_ONLY);

    Gates policy_without_gate;
    policy_without_gate.unrestricted_permitted = true;
    OBDUCK_CHECK(ladder.request(Mode::UNRESTRICTED, policy_without_gate) ==
                 ModeChange::REFUSED_TX_GATE_DISABLED);
    OBDUCK_CHECK(ladder.mode() == Mode::LISTEN_ONLY);
}

OBDUCK_TEST(unrestricted_needs_the_policy_as_well_as_the_gate) {
    ModeLadder ladder;
    OBDUCK_CHECK(ladder.request(Mode::UNRESTRICTED, gate_on()) ==
                 ModeChange::REFUSED_UNRESTRICTED_NOT_PERMITTED);
    OBDUCK_CHECK(ladder.mode() == Mode::LISTEN_ONLY);

    OBDUCK_CHECK(ladder.request(Mode::UNRESTRICTED, gate_on_unrestricted()) == ModeChange::CHANGED);
    OBDUCK_CHECK(ladder.mode() == Mode::UNRESTRICTED);
}

OBDUCK_TEST(listen_only_is_always_allowed_and_repeating_a_mode_is_unchanged) {
    ModeLadder ladder;
    OBDUCK_CHECK(ladder.request(Mode::LISTEN_ONLY, gate_off()) == ModeChange::UNCHANGED);
    OBDUCK_CHECK(ladder.request(Mode::DIAGNOSTIC, gate_on()) == ModeChange::CHANGED);
    OBDUCK_CHECK(ladder.request(Mode::DIAGNOSTIC, gate_on()) == ModeChange::UNCHANGED);
    OBDUCK_CHECK(ladder.request(Mode::LISTEN_ONLY, gate_off()) == ModeChange::CHANGED);
    OBDUCK_CHECK(ladder.mode() == Mode::LISTEN_ONLY);
}

OBDUCK_TEST(a_refused_request_leaves_a_transmitting_mode_where_it_was) {
    ModeLadder ladder;
    OBDUCK_CHECK(ladder.request(Mode::DIAGNOSTIC, gate_on()) == ModeChange::CHANGED);
    OBDUCK_CHECK(ladder.request(Mode::UNRESTRICTED, gate_on()) ==
                 ModeChange::REFUSED_UNRESTRICTED_NOT_PERMITTED);
    OBDUCK_CHECK(ladder.mode() == Mode::DIAGNOSTIC);
}

OBDUCK_TEST(switching_the_gate_off_drops_the_ladder_to_listen_only) {
    ModeLadder ladder;
    OBDUCK_CHECK(ladder.request(Mode::DIAGNOSTIC, gate_on()) == ModeChange::CHANGED);
    OBDUCK_CHECK(!ladder.reconcile(gate_on()));
    OBDUCK_CHECK(ladder.mode() == Mode::DIAGNOSTIC);

    OBDUCK_CHECK(ladder.reconcile(gate_off()));
    OBDUCK_CHECK(ladder.mode() == Mode::LISTEN_ONLY);
    OBDUCK_CHECK(!ladder.reconcile(gate_off()));
}

OBDUCK_TEST(losing_the_unrestricted_policy_drops_mode_two_to_listen_only) {
    ModeLadder ladder;
    OBDUCK_CHECK(ladder.request(Mode::UNRESTRICTED, gate_on_unrestricted()) == ModeChange::CHANGED);
    // Not to mode 1. Falling back means the mode nothing can object to, not the nearest one.
    OBDUCK_CHECK(ladder.reconcile(gate_on()));
    OBDUCK_CHECK(ladder.mode() == Mode::LISTEN_ONLY);
}

OBDUCK_TEST(the_wire_value_for_programming_and_unknown_values_are_refused) {
    Mode mode = Mode::UNRESTRICTED;
    OBDUCK_CHECK(mode_from_wire_value(0, mode));
    OBDUCK_CHECK(mode == Mode::LISTEN_ONLY);
    OBDUCK_CHECK(mode_from_wire_value(1, mode));
    OBDUCK_CHECK(mode == Mode::DIAGNOSTIC);
    OBDUCK_CHECK(mode_from_wire_value(2, mode));
    OBDUCK_CHECK(mode == Mode::UNRESTRICTED);

    mode = Mode::LISTEN_ONLY;
    OBDUCK_CHECK(!mode_from_wire_value(3, mode));
    OBDUCK_CHECK(!mode_from_wire_value(4, mode));
    OBDUCK_CHECK(!mode_from_wire_value(0xFFFFFFFFu, mode));
    OBDUCK_CHECK(mode == Mode::LISTEN_ONLY);
}

OBDUCK_TEST(the_diagnostic_allowlist_is_exactly_the_specified_ids) {
    OBDUCK_CHECK(is_diagnostic_request_id(0x7DF, false));
    for (uint32_t id = 0x7E0; id <= 0x7E7; id = id + 1) {
        OBDUCK_CHECK(is_diagnostic_request_id(id, false));
    }
    // Responses, and the IDs either side of the request range, are not requests.
    OBDUCK_CHECK(!is_diagnostic_request_id(0x7DE, false));
    OBDUCK_CHECK(!is_diagnostic_request_id(0x7E8, false));
    OBDUCK_CHECK(!is_diagnostic_request_id(0x7EF, false));
    OBDUCK_CHECK(!is_diagnostic_request_id(0x000, false));
    // The same numbers in the other ID format are different identifiers.
    OBDUCK_CHECK(!is_diagnostic_request_id(0x7DF, true));
    OBDUCK_CHECK(!is_diagnostic_request_id(0x18DB33F1 & 0x7FF, false));

    OBDUCK_CHECK(is_diagnostic_request_id(0x18DB33F1, true));
    OBDUCK_CHECK(is_diagnostic_request_id(0x18DA10F1, true));
    OBDUCK_CHECK(is_diagnostic_request_id(0x18DAFFF1, true));
    // 0x18DAF1xx is an ECU's response to the tester, not a request.
    OBDUCK_CHECK(!is_diagnostic_request_id(0x18DAF110, true));
    OBDUCK_CHECK(!is_diagnostic_request_id(0x18DA10F2, true));
    OBDUCK_CHECK(!is_diagnostic_request_id(0x18DB33F2, true));
    OBDUCK_CHECK(!is_diagnostic_request_id(0x19DA10F1, true));
}

OBDUCK_TEST(listen_only_permits_no_frame_at_all) {
    OBDUCK_CHECK(!transmit_permitted(Mode::LISTEN_ONLY, standard_frame(0x7DF)));
    OBDUCK_CHECK(!transmit_permitted(Mode::LISTEN_ONLY, standard_frame(0x123)));
}

OBDUCK_TEST(diagnostic_mode_permits_data_frames_to_request_ids_only) {
    OBDUCK_CHECK(transmit_permitted(Mode::DIAGNOSTIC, standard_frame(0x7DF)));
    OBDUCK_CHECK(transmit_permitted(Mode::DIAGNOSTIC, standard_frame(0x7E0)));
    OBDUCK_CHECK(transmit_permitted(Mode::DIAGNOSTIC, extended_frame(0x18DA10F1)));
    OBDUCK_CHECK(!transmit_permitted(Mode::DIAGNOSTIC, standard_frame(0x123)));
    OBDUCK_CHECK(!transmit_permitted(Mode::DIAGNOSTIC, standard_frame(0x7E8)));

    Frame remote = standard_frame(0x7DF);
    remote.remote = true;
    OBDUCK_CHECK(!transmit_permitted(Mode::DIAGNOSTIC, remote));
}

OBDUCK_TEST(unrestricted_mode_permits_any_valid_frame_and_no_invalid_one) {
    OBDUCK_CHECK(transmit_permitted(Mode::UNRESTRICTED, standard_frame(0x123)));
    OBDUCK_CHECK(transmit_permitted(Mode::UNRESTRICTED, extended_frame(0x1FFFFFFF)));

    OBDUCK_CHECK(!transmit_permitted(Mode::UNRESTRICTED, standard_frame(0x800)));
    OBDUCK_CHECK(!transmit_permitted(Mode::UNRESTRICTED, extended_frame(0x20000000)));
    Frame too_long = standard_frame(0x123);
    too_long.dlc = 9;
    OBDUCK_CHECK(!transmit_permitted(Mode::UNRESTRICTED, too_long));
}
