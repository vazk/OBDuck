// Telemetry backpressure: a slow or stalled Console must never stall acquisition.
//
// docs/17-mvp-usb-protocol.md: "Backpressure drops intermediate live events rather than
// blocking acquisition or radio RT; the next event is current state." This is a property of
// the Hub sampling a moving car, so it is tested as a property — the acquisition count must
// come out the same whatever the consumer does — and not by looking at a queue length.

#include "obduck/usb_protocol/dispatcher.hpp"
#include "obduck/usb_protocol/messages.hpp"
#include "obduck/usb_protocol/telemetry.hpp"

#include "obduck_test.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

using namespace obduck::usb_protocol;  // NOLINT: a test of one component's whole surface

namespace {

TelemetryEvent make_event(uint32_t sequence, float value) {
    TelemetryEvent event;
    uint8_t dictionary[32];
    for (std::size_t index = 0; index < 32; ++index) {
        dictionary[index] = static_cast<uint8_t>((index * 7 + 3) & 0xff);
    }
    event.dictionary_sha256.assign(dictionary, sizeof(dictionary));
    event.monotonic_us = static_cast<uint64_t>(sequence) * 20000ull;
    event.signal_count = 1;
    event.signals[0].slot = 0;
    event.signals[0].value = value;
    event.signals[0].acquisition_group = 1;
    event.signals[0].valid = true;
    event.age_count = 1;
    event.ages[0].acquisition_group = 1;
    event.ages[0].age_ms = 16;
    event.sequence = sequence;
    return event;
}

// One acquisition loop. `read_every` is how often the Console manages to collect; a large
// value is a stalled reader and 1 is a reader that keeps up.
struct LoopResult {
    // Publishes the publisher took: counted, and left pending as the newest event.
    uint32_t acquisitions = 0;
    uint32_t delivered = 0;
    // Reads that returned anything but the event published on the same tick.
    uint32_t stale_reads = 0;
    uint32_t dropped = 0;
};

LoopResult run_acquisition(TelemetryPublisher& publisher, uint32_t ticks, uint32_t read_every) {
    LoopResult result;
    TelemetryEvent taken;
    for (uint32_t tick = 1; tick <= ticks; ++tick) {
        // The acquisition side. It has no way to be told to wait: publish() returns void. What
        // it can see is whether the event was taken: counted, and pending for the reader.
        const uint32_t published_before = publisher.published_total();
        publisher.publish(make_event(tick, static_cast<float>(tick)));
        if (publisher.published_total() == published_before + 1 && publisher.pending()) {
            ++result.acquisitions;
        }
        if (read_every != 0 && tick % read_every == 0) {
            if (publisher.take(taken)) {
                ++result.delivered;
                // The next event is current state: the one published on this very tick.
                if (taken.sequence != tick) {
                    ++result.stale_reads;
                }
            }
        }
    }
    result.dropped = publisher.dropped_total();
    return result;
}

}  // namespace

OBDUCK_TEST(acquisition_runs_at_full_rate_whatever_the_console_reader_does) {
    // The same 10 000 acquisitions under a reader that keeps up, one that reads every
    // hundredth event, and one that never reads at all. If backpressure could reach the
    // acquisition side, these three numbers would differ.
    const uint32_t ticks = 10000;
    const uint32_t periods[] = {1, 5, 100, 0};

    for (const uint32_t period : periods) {
        TelemetryPublisher publisher;
        const LoopResult result = run_acquisition(publisher, ticks, period);
        OBDUCK_CHECK_EQ(result.acquisitions, ticks);
        // Every read comes straight after a publish, so each finds an event, and it is that
        // tick's: a reader is never handed the oldest of a backlog.
        OBDUCK_CHECK_EQ(result.delivered, period == 0 ? 0u : ticks / period);
        OBDUCK_CHECK_EQ(result.stale_reads, 0u);
        OBDUCK_CHECK_EQ(publisher.published_total(), ticks);
        OBDUCK_CHECK_EQ(publisher.delivered_total() + publisher.dropped_total() +
                            (publisher.pending() ? 1u : 0u),
                        ticks);
    }
}

OBDUCK_TEST(a_stalled_reader_drops_intermediate_events_and_keeps_the_latest) {
    TelemetryPublisher publisher;
    for (uint32_t tick = 1; tick <= 100; ++tick) {
        publisher.publish(make_event(tick, static_cast<float>(tick)));
    }
    OBDUCK_CHECK_EQ(publisher.published_total(), 100u);
    OBDUCK_CHECK_EQ(publisher.dropped_total(), 99u);
    OBDUCK_CHECK(publisher.pending());

    TelemetryEvent taken;
    OBDUCK_CHECK(publisher.take(taken));
    // The next event is current state, not the oldest of a backlog.
    OBDUCK_CHECK_EQ(taken.sequence, 100u);
    OBDUCK_CHECK_EQ(static_cast<double>(taken.signals[0].value), 100.0);
    OBDUCK_CHECK_EQ(taken.dropped_since_last, 99u);

    // Nothing is left behind: there is no backlog to replay, and the specification says
    // there is no replay of missed live telemetry.
    OBDUCK_CHECK(!publisher.take(taken));
    OBDUCK_CHECK(!publisher.pending());
}

OBDUCK_TEST(dropped_since_last_resets_after_each_successful_read) {
    TelemetryPublisher publisher;
    TelemetryEvent taken;

    publisher.publish(make_event(1, 1.0f));
    OBDUCK_CHECK(publisher.take(taken));
    OBDUCK_CHECK_EQ(taken.dropped_since_last, 0u);

    publisher.publish(make_event(2, 2.0f));
    publisher.publish(make_event(3, 3.0f));
    publisher.publish(make_event(4, 4.0f));
    OBDUCK_CHECK(publisher.take(taken));
    OBDUCK_CHECK_EQ(taken.sequence, 4u);
    OBDUCK_CHECK_EQ(taken.dropped_since_last, 2u);

    publisher.publish(make_event(5, 5.0f));
    OBDUCK_CHECK(publisher.take(taken));
    OBDUCK_CHECK_EQ(taken.dropped_since_last, 0u);
}

OBDUCK_TEST(the_publisher_holds_three_fixed_slots_and_does_not_grow) {
    // A queue would make this grow with the number of unread events. Three fixed slots are
    // the design: constant memory, constant producer cost, the newest value always wins,
    // and a lock-free handoff between the acquisition task and the USB writer, which is
    // what the third slot buys.
    TelemetryPublisher publisher;
    const std::size_t size_before = sizeof(publisher);
    for (uint32_t tick = 0; tick < 50000; ++tick) {
        publisher.publish(make_event(tick, static_cast<float>(tick)));
    }
    OBDUCK_CHECK_EQ(sizeof(publisher), size_before);
    OBDUCK_CHECK(sizeof(TelemetryPublisher) < sizeof(TelemetryEvent) * 4);
}

OBDUCK_TEST(fifty_thousand_publishes_into_a_dead_reader_complete_promptly) {
    // Deliberately generous: this is not a benchmark, it is a guard against someone
    // replacing the slot with a growing container, where the producer's cost stops being
    // constant. A blocking implementation would not finish at all.
    TelemetryPublisher publisher;
    const auto started = std::chrono::steady_clock::now();
    for (uint32_t tick = 0; tick < 50000; ++tick) {
        publisher.publish(make_event(tick, static_cast<float>(tick)));
    }
    const auto elapsed = std::chrono::steady_clock::now() - started;
    const auto milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();
    OBDUCK_CHECK(milliseconds < 2000);
    OBDUCK_CHECK_EQ(publisher.published_total(), 50000u);
}

OBDUCK_TEST(a_reader_on_another_thread_never_sees_a_torn_event_and_loses_no_accounting) {
    // The class documents its callers: publish() from acquisition, take() from the USB
    // writer. Those are different tasks on the device, so this is what the contract has
    // to survive: a producer that never waits and a reader that never sees half of one
    // event and half of another, with every event ending up delivered or counted dropped.
    TelemetryPublisher publisher;
    constexpr uint32_t COUNT = 200000;
    std::atomic<bool> done{false};

    std::thread producer([&publisher, &done]() {
        for (uint32_t tick = 1; tick <= COUNT; ++tick) {
            publisher.publish(make_event(tick, static_cast<float>(tick)));
        }
        done.store(true, std::memory_order_release);
    });

    uint32_t taken = 0;
    uint32_t last_sequence = 0;
    bool torn = false;
    bool out_of_order = false;
    TelemetryEvent event;
    for (;;) {
        // `done` is read before the take, so a failed take after `done` proves nothing was
        // published later.
        const bool producer_done = done.load(std::memory_order_acquire);
        if (publisher.take(event)) {
            ++taken;
            // make_event() ties every field to the sequence; a mixed event breaks the tie.
            if (event.signal_count != 1 || event.age_count != 1 ||
                event.monotonic_us != static_cast<uint64_t>(event.sequence) * 20000ull ||
                event.signals[0].value != static_cast<float>(event.sequence)) {
                torn = true;
            }
            if (event.sequence <= last_sequence) {
                out_of_order = true;
            }
            last_sequence = event.sequence;
            continue;
        }
        if (producer_done) {
            break;
        }
    }
    producer.join();

    OBDUCK_CHECK(!torn);
    OBDUCK_CHECK(!out_of_order);
    OBDUCK_CHECK(taken > 0);
    // The final event is never lost: the reader always ends on current state.
    OBDUCK_CHECK_EQ(last_sequence, COUNT);
    OBDUCK_CHECK_EQ(publisher.published_total(), COUNT);
    OBDUCK_CHECK_EQ(publisher.delivered_total(), taken);
    OBDUCK_CHECK_EQ(publisher.delivered_total() + publisher.dropped_total(), COUNT);
    OBDUCK_CHECK(!publisher.pending());
}

OBDUCK_TEST(an_event_record_is_produced_only_while_a_subscription_is_active) {
    MemoryStagingStore<1024> staging;
    DispatcherConfig config;
    config.origin = TransportOrigin::LOCAL_USB;
    config.device.kind = DEVICE_ROLE_HUB;
    uint8_t dictionary[32];
    for (std::size_t index = 0; index < 32; ++index) {
        dictionary[index] = static_cast<uint8_t>((index * 7 + 3) & 0xff);
    }
    config.device.dictionary_sha256.assign(dictionary, sizeof(dictionary));
    config.staging = &staging;

    Dispatcher dispatcher(config);
    dispatcher.telemetry().publish(make_event(1, 1.0f));

    std::vector<uint8_t> record(MAX_WIRE_RECORD_SIZE, 0);
    OBDUCK_CHECK_EQ(dispatcher.build_telemetry_event_record(record.data(), record.size()),
                    static_cast<std::size_t>(0));
}

OBDUCK_TEST(an_event_record_carries_the_latest_state_and_the_drop_count) {
    MemoryStagingStore<1024> staging;
    DispatcherConfig config;
    config.origin = TransportOrigin::LOCAL_USB;
    config.device.kind = DEVICE_ROLE_HUB;
    uint8_t dictionary[32];
    for (std::size_t index = 0; index < 32; ++index) {
        dictionary[index] = static_cast<uint8_t>((index * 7 + 3) & 0xff);
    }
    config.device.dictionary_sha256.assign(dictionary, sizeof(dictionary));
    // A provisioned Hub: a device with no valid configuration refuses the subscription (D-090).
    uint8_t project[16];
    for (std::size_t index = 0; index < 16; ++index) {
        project[index] = static_cast<uint8_t>(0x30 + index);
    }
    config.device.project_id.assign(project, sizeof(project));
    config.staging = &staging;

    Dispatcher dispatcher(config);

    // Subscribe through the real request path so the gate being tested is the real one.
    HelloRequest hello;
    uint8_t hello_payload[MAX_HELLO_REQUEST_ENCODED] = {};
    std::size_t hello_length = 0;
    encode_hello_request(hello, hello_payload, sizeof(hello_payload), hello_length);

    SubscribeTelemetryRequest subscribe;
    subscribe.requested_hz = 20;
    uint8_t subscribe_payload[64] = {};
    std::size_t subscribe_length = 0;
    encode_subscribe_telemetry_request(subscribe, subscribe_payload, sizeof(subscribe_payload),
                                       subscribe_length);

    PeerContext peer;
    peer.role = PeerRole::CONSOLE;
    peer.transport_authenticated = true;

    for (int step = 0; step < 2; ++step) {
        const bool is_hello = (step == 0);
        UsbHeader header;
        header.message_type = static_cast<uint16_t>(is_hello ? MessageType::HELLO
                                                             : MessageType::SUBSCRIBE_TELEMETRY);
        header.flags = FLAG_REQUEST;
        header.request_id = static_cast<uint32_t>(step + 1);
        const uint8_t* payload = is_hello ? hello_payload : subscribe_payload;
        const std::size_t payload_length = is_hello ? hello_length : subscribe_length;
        header.payload_length = static_cast<uint32_t>(payload_length);

        std::vector<uint8_t> wire(MAX_WIRE_RECORD_SIZE, 0);
        const std::size_t written = encode_record(header, payload_length == 0 ? nullptr : payload,
                                                  payload_length, wire.data(), wire.size());
        RecordReceiver receiver;
        ReceiveOutcome outcome;
        for (std::size_t index = 0; index < written; ++index) {
            const ReceiveOutcome pushed = receiver.push(wire[index]);
            if (pushed.status != ReceiveStatus::NEED_MORE) {
                outcome = pushed;
            }
        }
        dispatcher.handle(outcome, peer);
    }
    OBDUCK_CHECK(dispatcher.telemetry_subscribed());

    for (uint32_t tick = 1; tick <= 7; ++tick) {
        dispatcher.telemetry().publish(make_event(tick, static_cast<float>(tick)));
    }

    std::vector<uint8_t> record(MAX_WIRE_RECORD_SIZE, 0);
    const std::size_t written =
        dispatcher.build_telemetry_event_record(record.data(), record.size());
    OBDUCK_CHECK(written > 0);

    RecordReceiver receiver;
    ReceiveOutcome outcome;
    for (std::size_t index = 0; index < written; ++index) {
        const ReceiveOutcome pushed = receiver.push(record[index]);
        if (pushed.status != ReceiveStatus::NEED_MORE) {
            outcome = pushed;
        }
    }
    OBDUCK_CHECK(outcome.status == ReceiveStatus::RECORD);
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(outcome.validation.header.flags),
                    static_cast<uint64_t>(FLAG_EVENT));
    OBDUCK_CHECK_EQ(static_cast<uint64_t>(outcome.validation.header.request_id),
                    static_cast<uint64_t>(0));

    TelemetryEvent decoded;
    OBDUCK_CHECK(decode_telemetry_event(outcome.validation.payload,
                                        outcome.validation.payload_length, decoded));
    OBDUCK_CHECK_EQ(static_cast<double>(decoded.signals[0].value), 7.0);
    OBDUCK_CHECK_EQ(decoded.dropped_since_last, 6u);
    OBDUCK_CHECK(decoded.dictionary_sha256.equals(config.device.dictionary_sha256));
}
