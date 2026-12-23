// The vendored nanopb runtime and the committed generated message definitions (D-059).
//
// This is the host half of "vendoring keeps host and device compiling byte-identical code".
// It proves three things that all fail silently otherwise:
//
//   1. The runtime and the generated sources compile and round-trip a real message.
//   2. Decoding allocates nothing. Every bytes, string and repeated field is a fixed array
//      because schema/*.options bounds it; a field that lost its bound would compile to a
//      pb_callback_t and still build, so the bounds are asserted here as sizes.
//   3. An over-long field is refused, not truncated. Silent truncation on a bounded field
//      is the wrong-data failure invariant 1 exists to prevent.
//
// The bounds below are quoted from schema/control.options and schema/usb.options. If one of
// those files changes deliberately, this test changes with it - that is the point. It is
// not a duplicate of tools/check_proto_options.py: that tool reads the .options text, this
// one measures the C structs a compiler actually produced.

#include "control.pb.h"
#include "usb.pb.h"

#include "pb_decode.h"
#include "pb_encode.h"

#include "obduck_test.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

// control.options: the largest message the envelope carries, a full 1024-byte EchoRequest
// (D-075), rounded to an even size so nanopb enforces it exactly. Not one ESP-NOW packet
// any more: an envelope that large spans five ctl fragments.
constexpr std::size_t CTL_ENVELOPE_BODY_MAX = 1034;
constexpr std::size_t DEVICE_ID_BYTES = 16;          // docs/14-wire-format.md
constexpr std::size_t SHA256_BYTES = 32;
constexpr std::size_t FW_VERSION_MAX = 33;              // 32 characters plus nanopb's terminator
constexpr std::size_t PROVISION_CHUNK_MAX = 1024;    // docs/17-mvp-usb-protocol.md step 3

}  // namespace

// PB_ENABLE_MALLOC turns bounded fields into heap pointers. It must never be on: the RT
// path is allocation-free by construction, not by discipline.
#ifdef PB_ENABLE_MALLOC
#error "PB_ENABLE_MALLOC must stay off: the RT path allocates nothing (docs/14-wire-format.md)"
#endif

OBDUCK_TEST(vendored_runtime_is_the_pinned_version) {
    // versions.json pins nanopb-0.4.9.2 and tools/vendor_nanopb.py --check verifies the
    // vendored files against it. This asserts the header the compiler actually read.
    OBDUCK_CHECK_EQ(std::string(NANOPB_VERSION), std::string("nanopb-0.4.9.2"));
}

OBDUCK_TEST(bounded_fields_are_fixed_arrays_not_callbacks) {
    obduck_ctl_CtlEnvelope envelope = obduck_ctl_CtlEnvelope_init_zero;
    OBDUCK_CHECK_EQ(sizeof(envelope.body.bytes), CTL_ENVELOPE_BODY_MAX);

    obduck_ctl_DeviceInfo info = obduck_ctl_DeviceInfo_init_zero;
    OBDUCK_CHECK_EQ(sizeof(info.device_id.bytes), DEVICE_ID_BYTES);
    OBDUCK_CHECK_EQ(sizeof(info.dictionary_sha256.bytes), SHA256_BYTES);
    OBDUCK_CHECK_EQ(sizeof(info.fw_version), FW_VERSION_MAX);

    obduck_usb_WriteProvisionChunkRequest chunk =
        obduck_usb_WriteProvisionChunkRequest_init_zero;
    OBDUCK_CHECK_EQ(sizeof(chunk.data.bytes), PROVISION_CHUNK_MAX);
    OBDUCK_CHECK_EQ(sizeof(chunk.transaction_id.bytes), DEVICE_ID_BYTES);
}

OBDUCK_TEST(repeated_fields_are_bounded_arrays) {
    // usb.options: TelemetryEvent.signals max_count:32, ages max_count:8. The 32 is
    // deliberately not the radio's 16-slot topic bound (D-055) - see usb.options - and is
    // flagged in rollout/MVP-PLAN-implementation-notes.md as needing the USB protocol
    // document to say so normatively.
    obduck_usb_TelemetryEvent event = obduck_usb_TelemetryEvent_init_zero;
    OBDUCK_CHECK_EQ(sizeof(event.signals) / sizeof(event.signals[0]), std::size_t(32));
    OBDUCK_CHECK_EQ(sizeof(event.ages) / sizeof(event.ages[0]), std::size_t(8));
    OBDUCK_CHECK_EQ(sizeof(event.dictionary_sha256.bytes), SHA256_BYTES);
}

OBDUCK_TEST(a_control_envelope_round_trips) {
    obduck_ctl_CtlEnvelope written = obduck_ctl_CtlEnvelope_init_zero;
    written.msg_type = 7;
    written.critical = true;
    written.body.size = 4;
    written.body.bytes[0] = 0xde;
    written.body.bytes[1] = 0xad;
    written.body.bytes[2] = 0xbe;
    written.body.bytes[3] = 0xef;

    std::vector<uint8_t> buffer(obduck_ctl_CtlEnvelope_size);
    pb_ostream_t out = pb_ostream_from_buffer(buffer.data(), buffer.size());
    OBDUCK_CHECK(pb_encode(&out, obduck_ctl_CtlEnvelope_fields, &written));
    OBDUCK_CHECK(out.bytes_written > 0);

    obduck_ctl_CtlEnvelope read = obduck_ctl_CtlEnvelope_init_zero;
    pb_istream_t in = pb_istream_from_buffer(buffer.data(), out.bytes_written);
    OBDUCK_CHECK(pb_decode(&in, obduck_ctl_CtlEnvelope_fields, &read));

    OBDUCK_CHECK_EQ(read.msg_type, written.msg_type);
    OBDUCK_CHECK_EQ(read.critical, written.critical);
    OBDUCK_CHECK_EQ(read.body.size, written.body.size);
    OBDUCK_CHECK_EQ(std::memcmp(read.body.bytes, written.body.bytes, read.body.size), 0);
}

OBDUCK_TEST(an_oversized_body_is_refused_not_truncated) {
    // Hand-build a CtlEnvelope whose body field declares one byte more than the bound.
    // nanopb must reject the message. A decoder that truncated instead would hand the
    // dispatcher a short body that still looked well formed.
    constexpr std::size_t OVERSIZED = CTL_ENVELOPE_BODY_MAX + 1;
    std::vector<uint8_t> encoded;
    encoded.push_back((3 << 3) | 2);                            // field 3, length-delimited
    encoded.push_back(static_cast<uint8_t>((OVERSIZED & 0x7f) | 0x80));
    static_assert(OVERSIZED >> 7 < 0x80, "the length must fit a two-byte varint");
    encoded.push_back(static_cast<uint8_t>(OVERSIZED >> 7));    // varint, bound + 1
    encoded.insert(encoded.end(), OVERSIZED, 0x5a);

    obduck_ctl_CtlEnvelope read = obduck_ctl_CtlEnvelope_init_zero;
    pb_istream_t in = pb_istream_from_buffer(encoded.data(), encoded.size());
    OBDUCK_CHECK(!pb_decode(&in, obduck_ctl_CtlEnvelope_fields, &read));
    OBDUCK_CHECK_EQ(read.body.size, uint16_t(0));
}

OBDUCK_TEST(a_body_at_exactly_the_bound_is_accepted) {
    // The complement of the test above: the bound is inclusive, so an off-by-one in either
    // direction is caught.
    obduck_ctl_CtlEnvelope written = obduck_ctl_CtlEnvelope_init_zero;
    written.msg_type = 1;
    written.body.size = static_cast<uint16_t>(CTL_ENVELOPE_BODY_MAX);
    std::memset(written.body.bytes, 0x5a, CTL_ENVELOPE_BODY_MAX);

    std::vector<uint8_t> buffer(obduck_ctl_CtlEnvelope_size);
    pb_ostream_t out = pb_ostream_from_buffer(buffer.data(), buffer.size());
    OBDUCK_CHECK(pb_encode(&out, obduck_ctl_CtlEnvelope_fields, &written));

    obduck_ctl_CtlEnvelope read = obduck_ctl_CtlEnvelope_init_zero;
    pb_istream_t in = pb_istream_from_buffer(buffer.data(), out.bytes_written);
    OBDUCK_CHECK(pb_decode(&in, obduck_ctl_CtlEnvelope_fields, &read));
    OBDUCK_CHECK_EQ(read.body.size, uint16_t(CTL_ENVELOPE_BODY_MAX));
}

OBDUCK_TEST(a_telemetry_event_round_trips_a_full_signal_set) {
    obduck_usb_TelemetryEvent written = obduck_usb_TelemetryEvent_init_zero;
    written.monotonic_us = 1234567890123ULL;
    written.sequence = 42;
    written.dictionary_sha256.size = SHA256_BYTES;
    std::memset(written.dictionary_sha256.bytes, 0xa5, SHA256_BYTES);

    const std::size_t capacity = sizeof(written.signals) / sizeof(written.signals[0]);
    written.signals_count = static_cast<pb_size_t>(capacity);
    for (std::size_t index = 0; index < capacity; index = index + 1) {
        written.signals[index].slot = static_cast<uint32_t>(index);
        written.signals[index].value = static_cast<float>(index) * 1.5f;
    }

    std::vector<uint8_t> buffer(obduck_usb_TelemetryEvent_size);
    pb_ostream_t out = pb_ostream_from_buffer(buffer.data(), buffer.size());
    OBDUCK_CHECK(pb_encode(&out, obduck_usb_TelemetryEvent_fields, &written));

    obduck_usb_TelemetryEvent read = obduck_usb_TelemetryEvent_init_zero;
    pb_istream_t in = pb_istream_from_buffer(buffer.data(), out.bytes_written);
    OBDUCK_CHECK(pb_decode(&in, obduck_usb_TelemetryEvent_fields, &read));

    OBDUCK_CHECK_EQ(std::size_t(read.signals_count), capacity);
    OBDUCK_CHECK_EQ(read.signals[capacity - 1].slot, uint32_t(capacity - 1));
    OBDUCK_CHECK_EQ(read.monotonic_us, written.monotonic_us);

    // docs/17-mvp-usb-protocol.md caps a record payload at 2048 bytes. A widest-case event
    // that did not fit could never be sent, so the bound and the cap are checked together.
    OBDUCK_CHECK(out.bytes_written <= 2048);
}
