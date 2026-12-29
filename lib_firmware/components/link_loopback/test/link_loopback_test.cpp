#include "obduck/link_loopback/link_loopback.hpp"

#include "obduck_test.hpp"

#include <cstring>
#include <string>
#include <vector>

namespace {

using obduck::link::Address;
using obduck::link::Frame;
using obduck::link::Link;
using obduck::link::Status;
using obduck::link_loopback::LoopbackLink;
using obduck::link_loopback::LoopbackNetwork;

const Address HUB_ADDRESS = {{0x24, 0x6f, 0x28, 0x00, 0x00, 0x01}};
const Address GAUGE_ONE_ADDRESS = {{0x24, 0x6f, 0x28, 0x00, 0x00, 0x20}};
const Address GAUGE_TWO_ADDRESS = {{0x24, 0x6f, 0x28, 0x00, 0x00, 0x21}};
const Address ABSENT_ADDRESS = {{0xde, 0xad, 0xbe, 0xef, 0x00, 0x00}};

std::string status_text(Status status) {
    return std::string(obduck::link::status_name(status));
}

// Collects everything an endpoint receives so a test can assert on it afterwards.
struct FrameRecorder {
    std::vector<Frame> frames;

    static void on_frame(void* context, const Frame& frame) {
        static_cast<FrameRecorder*>(context)->frames.push_back(frame);
    }

    void listen_on(Link& endpoint) {
        endpoint.set_receive_handler(&FrameRecorder::on_frame, this);
    }

    std::size_t count() const {
        return frames.size();
    }

    std::string payload_text(std::size_t index) const {
        const Frame& frame = frames[index];
        return std::string(reinterpret_cast<const char*>(frame.payload.data()), frame.length);
    }
};

Status send_text(Link& endpoint, const Address& destination, const std::string& text) {
    return endpoint.send(destination, reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

// Stands in for every layer above `link`: it is handed a Link& and has no way to discover
// whether it is talking to loopback, ESP-NOW or USB. PROJECT.md invariant 9.
Status publish_through_any_link(Link& transport, const Address& destination) {
    const uint8_t telemetry_bytes[4] = {0x01, 0x02, 0x03, 0x04};
    return transport.send(destination, telemetry_bytes, sizeof(telemetry_bytes));
}

OBDUCK_TEST(unicast_reaches_only_the_addressed_endpoint) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
    LoopbackLink gauge_two(network, GAUGE_TWO_ADDRESS);

    FrameRecorder gauge_one_recorder;
    FrameRecorder gauge_two_recorder;
    gauge_one_recorder.listen_on(gauge_one);
    gauge_two_recorder.listen_on(gauge_two);

    OBDUCK_CHECK_EQ(status_text(send_text(hub, GAUGE_ONE_ADDRESS, "status")), std::string("OK"));
    OBDUCK_CHECK_EQ(network.pump(), static_cast<std::size_t>(1));

    OBDUCK_CHECK_EQ(gauge_one_recorder.count(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(gauge_two_recorder.count(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(gauge_one_recorder.payload_text(0), std::string("status"));
    OBDUCK_CHECK(gauge_one_recorder.frames[0].source == HUB_ADDRESS);
}

OBDUCK_TEST(broadcast_reaches_every_other_endpoint_but_not_the_sender) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
    LoopbackLink gauge_two(network, GAUGE_TWO_ADDRESS);

    FrameRecorder hub_recorder;
    FrameRecorder gauge_one_recorder;
    FrameRecorder gauge_two_recorder;
    hub_recorder.listen_on(hub);
    gauge_one_recorder.listen_on(gauge_one);
    gauge_two_recorder.listen_on(gauge_two);

    const Status send_status = send_text(hub, obduck::link::ADDRESS_BROADCAST, "rt");
    OBDUCK_CHECK_EQ(status_text(send_status), std::string("OK"));

    // One broadcast frame, two endpoint deliveries: the fan-out the `rt` plane depends on.
    OBDUCK_CHECK_EQ(network.pump(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(gauge_one_recorder.count(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(gauge_two_recorder.count(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(hub_recorder.count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(nothing_is_delivered_until_the_network_is_pumped) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);

    FrameRecorder gauge_one_recorder;
    gauge_one_recorder.listen_on(gauge_one);

    OBDUCK_CHECK_EQ(status_text(send_text(hub, GAUGE_ONE_ADDRESS, "queued")), std::string("OK"));
    OBDUCK_CHECK_EQ(gauge_one_recorder.count(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(network.pending_count(), static_cast<std::size_t>(1));

    network.pump();
    OBDUCK_CHECK_EQ(gauge_one_recorder.count(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(network.pending_count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_full_mtu_payload_survives_byte_for_byte) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);

    FrameRecorder gauge_one_recorder;
    gauge_one_recorder.listen_on(gauge_one);

    std::vector<uint8_t> payload(obduck::link::LINK_MAX_PAYLOAD_BYTES, 0);
    for (std::size_t index = 0; index < payload.size(); index = index + 1) {
        payload[index] = static_cast<uint8_t>(index % 256);
    }

    const Status send_status = hub.send(GAUGE_ONE_ADDRESS, payload.data(), payload.size());
    OBDUCK_CHECK_EQ(status_text(send_status), std::string("OK"));
    network.pump();

    OBDUCK_CHECK_EQ(gauge_one_recorder.count(), static_cast<std::size_t>(1));

    const Frame& received = gauge_one_recorder.frames[0];
    OBDUCK_CHECK_EQ(received.length, obduck::link::LINK_MAX_PAYLOAD_BYTES);
    OBDUCK_CHECK_EQ(std::memcmp(received.payload.data(), payload.data(), payload.size()), 0);
}

OBDUCK_TEST(a_payload_over_the_mtu_is_rejected_at_send) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);

    const std::vector<uint8_t> payload(obduck::link::LINK_MAX_PAYLOAD_BYTES + 1, 0xa5);
    const Status send_status = hub.send(GAUGE_ONE_ADDRESS, payload.data(), payload.size());

    OBDUCK_CHECK_EQ(status_text(send_status), std::string("PAYLOAD_TOO_LARGE"));
    OBDUCK_CHECK_EQ(network.pending_count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(an_empty_or_null_payload_is_rejected_at_send) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);

    const uint8_t some_byte = 0x11;

    OBDUCK_CHECK_EQ(status_text(hub.send(GAUGE_ONE_ADDRESS, &some_byte, 0)),
                    std::string("INVALID_ARGUMENT"));
    OBDUCK_CHECK_EQ(status_text(hub.send(GAUGE_ONE_ADDRESS, nullptr, 4)),
                    std::string("INVALID_ARGUMENT"));
    OBDUCK_CHECK_EQ(network.pending_count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(unicast_to_an_unattached_address_is_rejected_at_send) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);

    OBDUCK_CHECK_EQ(status_text(send_text(hub, ABSENT_ADDRESS, "nobody")),
                    std::string("UNKNOWN_PEER"));
    OBDUCK_CHECK_EQ(network.pending_count(), static_cast<std::size_t>(0));
}

OBDUCK_TEST(a_full_queue_is_reported_rather_than_dropped_silently) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);

    FrameRecorder gauge_one_recorder;
    gauge_one_recorder.listen_on(gauge_one);

    for (std::size_t index = 0; index < obduck::link_loopback::LOOPBACK_QUEUE_CAPACITY;
         index = index + 1) {
        OBDUCK_CHECK_EQ(status_text(send_text(hub, GAUGE_ONE_ADDRESS, "f")), std::string("OK"));
    }

    OBDUCK_CHECK_EQ(status_text(send_text(hub, GAUGE_ONE_ADDRESS, "overflow")),
                    std::string("QUEUE_FULL"));
    OBDUCK_CHECK_EQ(network.pending_count(), obduck::link_loopback::LOOPBACK_QUEUE_CAPACITY);

    network.pump();
    OBDUCK_CHECK_EQ(gauge_one_recorder.count(), obduck::link_loopback::LOOPBACK_QUEUE_CAPACITY);
}

OBDUCK_TEST(frames_are_delivered_in_the_order_they_were_sent) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);

    FrameRecorder gauge_one_recorder;
    gauge_one_recorder.listen_on(gauge_one);

    send_text(hub, GAUGE_ONE_ADDRESS, "first");
    send_text(hub, GAUGE_ONE_ADDRESS, "second");
    send_text(hub, GAUGE_ONE_ADDRESS, "third");
    network.pump();

    OBDUCK_CHECK_EQ(gauge_one_recorder.count(), static_cast<std::size_t>(3));
    OBDUCK_CHECK_EQ(gauge_one_recorder.payload_text(0), std::string("first"));
    OBDUCK_CHECK_EQ(gauge_one_recorder.payload_text(1), std::string("second"));
    OBDUCK_CHECK_EQ(gauge_one_recorder.payload_text(2), std::string("third"));
}

OBDUCK_TEST(an_endpoint_that_leaves_the_network_stops_receiving) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);

    FrameRecorder gauge_one_recorder;

    {
        LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
        gauge_one_recorder.listen_on(gauge_one);

        send_text(hub, GAUGE_ONE_ADDRESS, "while attached");
        network.pump();
        OBDUCK_CHECK_EQ(gauge_one_recorder.count(), static_cast<std::size_t>(1));
    }

    OBDUCK_CHECK_EQ(status_text(send_text(hub, GAUGE_ONE_ADDRESS, "after detach")),
                    std::string("UNKNOWN_PEER"));

    OBDUCK_CHECK_EQ(status_text(send_text(hub, obduck::link::ADDRESS_BROADCAST, "orphan")),
                    std::string("OK"));
    OBDUCK_CHECK_EQ(network.pump(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(gauge_one_recorder.count(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(network.undeliverable_count(), static_cast<std::size_t>(1));
}

OBDUCK_TEST(a_frame_stays_in_flight_until_the_network_carries_it_lost_or_not) {
    // ESP-NOW's send callback, simulated: the layer above sends its next ctl frame only once
    // the last has left (D-109).
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
    const Link& as_link = hub;
    OBDUCK_CHECK_EQ(as_link.frames_in_flight(), 0u);
    OBDUCK_CHECK_EQ(status_text(send_text(hub, GAUGE_ONE_ADDRESS, "one")), std::string("OK"));
    OBDUCK_CHECK_EQ(status_text(send_text(hub, ABSENT_ADDRESS, "refused")),
                    std::string("UNKNOWN_PEER"));
    OBDUCK_CHECK_EQ(status_text(send_text(hub, obduck::link::ADDRESS_BROADCAST, "two")),
                    std::string("OK"));
    // A refused frame was never in flight.
    OBDUCK_CHECK_EQ(as_link.frames_in_flight(), 2u);
    OBDUCK_CHECK_EQ(gauge_one.frames_in_flight(), 0u);

    obduck::link_loopback::FaultConfig faults;
    faults.loss_ppm = obduck::link_loopback::FAULT_PPM_ALWAYS;
    network.set_faults(faults);
    network.pump();
    OBDUCK_CHECK_EQ(as_link.frames_in_flight(), 0u);

    // A driver whose callback never comes: the count stays until the layer above forgets it,
    // and never goes below zero.
    hub.withhold_send_completion(true);
    send_text(hub, GAUGE_ONE_ADDRESS, "three");
    network.pump();
    OBDUCK_CHECK_EQ(as_link.frames_in_flight(), 1u);
    hub.forget_frame_in_flight();
    hub.forget_frame_in_flight();
    OBDUCK_CHECK_EQ(as_link.frames_in_flight(), 0u);
    hub.withhold_send_completion(false);

    // A sender that leaves before its frame crosses is not told about it.
    {
        LoopbackLink brief(network, GAUGE_TWO_ADDRESS);
        send_text(brief, HUB_ADDRESS, "four");
        OBDUCK_CHECK_EQ(brief.frames_in_flight(), 1u);
    }
    network.pump();
}

OBDUCK_TEST(a_caller_holding_only_the_link_interface_can_publish) {
    // Invariant 9 in executable form: this test never names LoopbackLink after
    // construction, so nothing here could depend on which link is underneath.
    LoopbackNetwork network;
    LoopbackLink hub_endpoint(network, HUB_ADDRESS);
    LoopbackLink gauge_endpoint(network, GAUGE_ONE_ADDRESS);

    Link& publisher = hub_endpoint;
    Link& subscriber = gauge_endpoint;

    FrameRecorder subscriber_recorder;
    subscriber_recorder.listen_on(subscriber);

    OBDUCK_CHECK_EQ(publisher.max_payload_bytes(), obduck::link::LINK_MAX_PAYLOAD_BYTES);
    OBDUCK_CHECK(publisher.local_address() == HUB_ADDRESS);

    const Status publish_status =
        publish_through_any_link(publisher, obduck::link::ADDRESS_BROADCAST);
    OBDUCK_CHECK_EQ(status_text(publish_status), std::string("OK"));

    network.pump();
    OBDUCK_CHECK_EQ(subscriber_recorder.count(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(subscriber_recorder.frames[0].length, static_cast<std::size_t>(4));
}

OBDUCK_TEST(a_frame_sent_from_a_receive_handler_lands_in_the_next_pump) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);

    // A handler that answers every frame it receives. Without the snapshot in pump(), this
    // is how a test rig hangs.
    struct Responder {
        Link* endpoint = nullptr;
        std::size_t received = 0;

        static void on_frame(void* context, const Frame& frame) {
            Responder* responder = static_cast<Responder*>(context);
            responder->received = responder->received + 1;

            const uint8_t reply_byte = 0x5a;
            responder->endpoint->send(frame.source, &reply_byte, 1);
        }
    };

    Responder responder;
    responder.endpoint = &gauge_one;
    gauge_one.set_receive_handler(&Responder::on_frame, &responder);

    FrameRecorder hub_recorder;
    hub_recorder.listen_on(hub);

    send_text(hub, GAUGE_ONE_ADDRESS, "ping");

    OBDUCK_CHECK_EQ(network.pump(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(responder.received, static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(hub_recorder.count(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(network.pending_count(), static_cast<std::size_t>(1));

    OBDUCK_CHECK_EQ(network.pump(), static_cast<std::size_t>(1));
    OBDUCK_CHECK_EQ(hub_recorder.count(), static_cast<std::size_t>(1));

    // Stop the ping-pong before the test ends.
    gauge_one.set_receive_handler(nullptr, nullptr);
    network.pump();
}


// ---------------------------------------------------------------------------------------
// Fault injection. Every scenario below is deterministic: a failure here reproduces exactly.
// ---------------------------------------------------------------------------------------

using obduck::link_loopback::FAULT_PPM_ALWAYS;
using obduck::link_loopback::FaultConfig;

// Sends `count` broadcasts numbered 0..count-1 in their first two bytes, pumping whenever
// the medium is full, so a scenario can be longer than the queue.
void send_numbered_broadcasts(LoopbackNetwork& network, Link& sender, std::size_t count) {
    for (std::size_t index = 0; index < count; index = index + 1) {
        uint8_t payload[8] = {static_cast<uint8_t>(index), static_cast<uint8_t>(index >> 8),
                              0x10, 0x20, 0x30, 0x40, 0x50, 0x60};
        if (network.pending_count() == obduck::link_loopback::LOOPBACK_QUEUE_CAPACITY) {
            network.pump();
        }
        sender.send(obduck::link::ADDRESS_BROADCAST, payload, sizeof(payload));
    }
    network.pump();
}

std::size_t frame_number(const Frame& frame) {
    return static_cast<std::size_t>(frame.payload[0]) |
           (static_cast<std::size_t>(frame.payload[1]) << 8);
}

std::vector<std::size_t> received_numbers(const FrameRecorder& recorder) {
    std::vector<std::size_t> numbers;
    for (const Frame& frame : recorder.frames) {
        numbers.push_back(frame_number(frame));
    }
    return numbers;
}

std::size_t differing_bytes(const Frame& frame, const uint8_t* original, std::size_t length) {
    if (frame.length != length) {
        return length + 1;
    }
    std::size_t differences = 0;
    for (std::size_t index = 0; index < length; index = index + 1) {
        if (frame.payload[index] != original[index]) {
            differences = differences + 1;
        }
    }
    return differences;
}

OBDUCK_TEST(a_perfect_medium_is_the_default_and_injects_nothing) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
    FrameRecorder recorder;
    recorder.listen_on(gauge_one);

    send_numbered_broadcasts(network, hub, 500);

    OBDUCK_CHECK_EQ(recorder.count(), static_cast<std::size_t>(500));
    OBDUCK_CHECK_EQ(network.fault_counters().lost, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(network.fault_counters().duplicated, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(network.fault_counters().corrupted, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(network.fault_counters().reordered, static_cast<std::size_t>(0));
}

OBDUCK_TEST(total_loss_drops_every_delivery_and_counts_it) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
    FrameRecorder recorder;
    recorder.listen_on(gauge_one);

    FaultConfig config;
    config.loss_ppm = FAULT_PPM_ALWAYS;
    network.set_faults(config);

    send_numbered_broadcasts(network, hub, 10);

    OBDUCK_CHECK_EQ(recorder.count(), static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(network.fault_counters().lost, static_cast<std::size_t>(10));
}

OBDUCK_TEST(partial_loss_is_near_its_rate_and_repeats_exactly_for_the_same_seed) {
    std::vector<std::size_t> first_run;
    std::vector<std::size_t> second_run;
    std::vector<std::size_t> other_seed_run;

    for (int run = 0; run < 3; run = run + 1) {
        LoopbackNetwork network;
        LoopbackLink hub(network, HUB_ADDRESS);
        LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
        FrameRecorder recorder;
        recorder.listen_on(gauge_one);

        FaultConfig config;
        config.seed = (run == 2) ? 99 : 7;
        config.loss_ppm = 250000;
        network.set_faults(config);

        send_numbered_broadcasts(network, hub, 4000);

        // 25 % of 4000 is 1000; the bound is roughly five standard deviations.
        OBDUCK_CHECK(network.fault_counters().lost > 870);
        OBDUCK_CHECK(network.fault_counters().lost < 1130);
        OBDUCK_CHECK_EQ(recorder.count() + network.fault_counters().lost,
                        static_cast<std::size_t>(4000));

        if (run == 0) {
            first_run = received_numbers(recorder);
        } else if (run == 1) {
            second_run = received_numbers(recorder);
        } else {
            other_seed_run = received_numbers(recorder);
        }
    }

    OBDUCK_CHECK(first_run == second_run);
    OBDUCK_CHECK(first_run != other_seed_run);
}

OBDUCK_TEST(loss_is_decided_separately_for_each_receiver_of_a_broadcast) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
    LoopbackLink gauge_two(network, GAUGE_TWO_ADDRESS);
    FrameRecorder first;
    FrameRecorder second;
    first.listen_on(gauge_one);
    second.listen_on(gauge_two);

    FaultConfig config;
    config.loss_ppm = 500000;
    network.set_faults(config);

    send_numbered_broadcasts(network, hub, 400);

    // Two radios do not lose the same frames. If loss were decided once per frame the two
    // lists would be identical.
    OBDUCK_CHECK(received_numbers(first) != received_numbers(second));
    OBDUCK_CHECK_EQ(first.count() + second.count() + network.fault_counters().lost,
                    static_cast<std::size_t>(800));
}

OBDUCK_TEST(duplication_hands_the_same_frame_over_twice) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
    FrameRecorder recorder;
    recorder.listen_on(gauge_one);

    FaultConfig config;
    config.duplicate_ppm = FAULT_PPM_ALWAYS;
    network.set_faults(config);

    OBDUCK_CHECK_EQ(status_text(send_text(hub, GAUGE_ONE_ADDRESS, "twice")), std::string("OK"));
    OBDUCK_CHECK_EQ(network.pump(), static_cast<std::size_t>(2));

    OBDUCK_CHECK_EQ(recorder.count(), static_cast<std::size_t>(2));
    OBDUCK_CHECK_EQ(recorder.payload_text(0), std::string("twice"));
    OBDUCK_CHECK_EQ(recorder.payload_text(1), std::string("twice"));
    OBDUCK_CHECK_EQ(network.fault_counters().duplicated, static_cast<std::size_t>(1));
}

OBDUCK_TEST(corruption_changes_exactly_one_byte_of_one_receivers_copy) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
    LoopbackLink gauge_two(network, GAUGE_TWO_ADDRESS);
    FrameRecorder first;
    FrameRecorder second;
    first.listen_on(gauge_one);
    second.listen_on(gauge_two);

    FaultConfig config;
    config.corrupt_ppm = 500000;
    network.set_faults(config);

    send_numbered_broadcasts(network, hub, 200);

    OBDUCK_CHECK_EQ(first.count(), static_cast<std::size_t>(200));
    OBDUCK_CHECK_EQ(second.count(), static_cast<std::size_t>(200));

    std::size_t corrupted = 0;
    std::size_t one_corrupted_other_intact = 0;
    for (std::size_t index = 0; index < 200; index = index + 1) {
        const uint8_t original[8] = {static_cast<uint8_t>(index), static_cast<uint8_t>(index >> 8),
                                     0x10, 0x20, 0x30, 0x40, 0x50, 0x60};
        const std::size_t first_diff = differing_bytes(first.frames[index], original, 8);
        const std::size_t second_diff = differing_bytes(second.frames[index], original, 8);
        OBDUCK_CHECK(first_diff <= 1);
        OBDUCK_CHECK(second_diff <= 1);
        corrupted = corrupted + first_diff + second_diff;
        if ((first_diff == 1) != (second_diff == 1)) {
            one_corrupted_other_intact = one_corrupted_other_intact + 1;
        }
    }

    OBDUCK_CHECK_EQ(corrupted, network.fault_counters().corrupted);
    OBDUCK_CHECK(corrupted > 150);
    // A corrupted copy is that receiver's copy only: the other receiver of the same
    // broadcast still has the bytes that were sent.
    OBDUCK_CHECK(one_corrupted_other_intact > 50);
}

OBDUCK_TEST(reordering_swaps_a_frame_with_the_one_queued_after_it) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
    FrameRecorder recorder;
    recorder.listen_on(gauge_one);

    FaultConfig config;
    config.reorder_ppm = FAULT_PPM_ALWAYS;
    network.set_faults(config);

    send_text(hub, GAUGE_ONE_ADDRESS, "one");
    send_text(hub, GAUGE_ONE_ADDRESS, "two");
    send_text(hub, GAUGE_ONE_ADDRESS, "three");
    send_text(hub, GAUGE_ONE_ADDRESS, "four");
    network.pump();

    OBDUCK_CHECK_EQ(recorder.count(), static_cast<std::size_t>(4));
    OBDUCK_CHECK_EQ(recorder.payload_text(0), std::string("two"));
    OBDUCK_CHECK_EQ(recorder.payload_text(1), std::string("one"));
    OBDUCK_CHECK_EQ(recorder.payload_text(2), std::string("four"));
    OBDUCK_CHECK_EQ(recorder.payload_text(3), std::string("three"));
    OBDUCK_CHECK_EQ(network.fault_counters().reordered, static_cast<std::size_t>(2));
}

OBDUCK_TEST(adding_a_fault_does_not_move_the_frames_another_fault_loses) {
    std::vector<std::size_t> loss_only;
    std::vector<std::size_t> loss_and_duplication;

    for (int run = 0; run < 2; run = run + 1) {
        LoopbackNetwork network;
        LoopbackLink hub(network, HUB_ADDRESS);
        LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
        FrameRecorder recorder;
        recorder.listen_on(gauge_one);

        FaultConfig config;
        config.seed = 2026;
        config.loss_ppm = 300000;
        config.duplicate_ppm = (run == 0) ? 0 : 500000;
        network.set_faults(config);

        send_numbered_broadcasts(network, hub, 600);

        std::vector<std::size_t> distinct;
        for (const std::size_t number : received_numbers(recorder)) {
            if (distinct.empty() || distinct.back() != number) {
                distinct.push_back(number);
            }
        }
        if (run == 0) {
            loss_only = distinct;
            OBDUCK_CHECK_EQ(network.fault_counters().duplicated, static_cast<std::size_t>(0));
        } else {
            loss_and_duplication = distinct;
            OBDUCK_CHECK(network.fault_counters().duplicated > 0);
        }
    }

    OBDUCK_CHECK(loss_only == loss_and_duplication);
}

OBDUCK_TEST(the_same_configuration_set_again_replays_the_same_faults) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
    FrameRecorder recorder;
    recorder.listen_on(gauge_one);

    FaultConfig config;
    config.seed = 11;
    config.loss_ppm = 400000;

    network.set_faults(config);
    send_numbered_broadcasts(network, hub, 100);
    const std::vector<std::size_t> first = received_numbers(recorder);
    const std::size_t first_lost = network.fault_counters().lost;

    recorder.frames.clear();
    network.set_faults(config);
    OBDUCK_CHECK_EQ(network.fault_counters().lost, static_cast<std::size_t>(0));
    send_numbered_broadcasts(network, hub, 100);

    OBDUCK_CHECK(first_lost > 0);
    OBDUCK_CHECK(received_numbers(recorder) == first);
}

OBDUCK_TEST(clearing_faults_restores_a_perfect_medium) {
    LoopbackNetwork network;
    LoopbackLink hub(network, HUB_ADDRESS);
    LoopbackLink gauge_one(network, GAUGE_ONE_ADDRESS);
    FrameRecorder recorder;
    recorder.listen_on(gauge_one);

    FaultConfig config;
    config.loss_ppm = FAULT_PPM_ALWAYS;
    config.corrupt_ppm = FAULT_PPM_ALWAYS;
    network.set_faults(config);
    network.clear_faults();

    send_numbered_broadcasts(network, hub, 50);

    OBDUCK_CHECK_EQ(recorder.count(), static_cast<std::size_t>(50));
    OBDUCK_CHECK_EQ(network.fault_counters().lost, static_cast<std::size_t>(0));
    OBDUCK_CHECK_EQ(network.fault_counters().corrupted, static_cast<std::size_t>(0));
}

}  // namespace
