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

}  // namespace
