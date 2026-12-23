#include "obduck/bench/records.hpp"

#include "obduck/beacon/beacon.hpp"
#include "obduck/radio_session/radio_session.hpp"
#include "obduck/wire/net_header.hpp"

#include <cstring>

namespace obduck {
namespace bench {

namespace {

// Decimal digits of an unsigned value, written backwards into `scratch`. No printf: the
// formatter runs once per frame on a board, and this is both cheaper and the same on every
// libc.
std::size_t unsigned_digits(uint64_t value, char* scratch) {
    std::size_t count = 0;
    do {
        scratch[count] = static_cast<char>('0' + (value % 10));
        value = value / 10;
        count = count + 1;
    } while (value != 0);
    return count;
}

const char* plane_text(uint8_t plane) {
    switch (plane) {
        case static_cast<uint8_t>(wire::Plane::RT):
            return "rt";
        case static_cast<uint8_t>(wire::Plane::CTL):
            return "ctl";
        case static_cast<uint8_t>(wire::Plane::BEACON):
            return "bcn";
        default:
            return "unknown";
    }
}

}  // namespace

LineBuilder::LineBuilder(char* out, std::size_t capacity, const char* type)
    : out_(out), capacity_(capacity) {
    if (out_ == nullptr || capacity_ == 0) {
        capacity_ = 0;
        truncated_ = true;
        return;
    }
    out_[0] = '\0';
    append(RECORD_PREFIX);
    append(" ");
    append(type);
}

void LineBuilder::append(const char* text) {
    if (capacity_ == 0) {
        return;
    }
    const std::size_t length = std::strlen(text);
    // One byte is kept for '\n' and one for the NUL.
    if (length_ + length + 2 > capacity_) {
        truncated_ = true;
        return;
    }
    std::memcpy(out_ + length_, text, length);
    length_ = length_ + length;
    out_[length_] = '\0';
}

LineBuilder& LineBuilder::add_unsigned(const char* key, uint64_t value) {
    char scratch[24];
    const std::size_t count = unsigned_digits(value, scratch);
    char text[48];
    std::size_t position = 0;
    text[position++] = ' ';
    for (const char* cursor = key; *cursor != '\0' && position < 20; cursor = cursor + 1) {
        text[position++] = *cursor;
    }
    text[position++] = '=';
    for (std::size_t index = 0; index < count; index = index + 1) {
        text[position++] = scratch[count - 1 - index];
    }
    text[position] = '\0';
    append(text);
    return *this;
}

LineBuilder& LineBuilder::add(const char* key, int64_t value) {
    if (value >= 0) {
        return add_unsigned(key, static_cast<uint64_t>(value));
    }
    char scratch[24];
    const uint64_t magnitude = static_cast<uint64_t>(-(value + 1)) + 1;
    const std::size_t count = unsigned_digits(magnitude, scratch);
    char text[48];
    std::size_t position = 0;
    text[position++] = ' ';
    for (const char* cursor = key; *cursor != '\0' && position < 20; cursor = cursor + 1) {
        text[position++] = *cursor;
    }
    text[position++] = '=';
    text[position++] = '-';
    for (std::size_t index = 0; index < count; index = index + 1) {
        text[position++] = scratch[count - 1 - index];
    }
    text[position] = '\0';
    append(text);
    return *this;
}

LineBuilder& LineBuilder::add_text(const char* key, const char* value) {
    append(" ");
    append(key);
    append("=");
    append(value == nullptr ? "-" : value);
    return *this;
}

LineBuilder& LineBuilder::add_fixed(const char* key, int64_t value, uint32_t scale,
                                    int decimals) {
    // value / scale, shown with `decimals` places, rounded half away from zero.
    if (scale == 0) {
        return add_text(key, "nan");
    }
    const bool negative = value < 0;
    uint64_t magnitude = negative ? static_cast<uint64_t>(-(value + 1)) + 1 : static_cast<uint64_t>(value);
    uint64_t power = 1;
    for (int index = 0; index < decimals; index = index + 1) {
        power = power * 10;
    }
    const uint64_t scaled = (magnitude * power + scale / 2) / scale;
    const uint64_t whole = scaled / power;
    const uint64_t fraction = scaled % power;

    char scratch[24];
    char text[64];
    std::size_t position = 0;
    text[position++] = ' ';
    for (const char* cursor = key; *cursor != '\0' && position < 20; cursor = cursor + 1) {
        text[position++] = *cursor;
    }
    text[position++] = '=';
    if (negative && scaled != 0) {
        text[position++] = '-';
    }
    std::size_t count = unsigned_digits(whole, scratch);
    for (std::size_t index = 0; index < count; index = index + 1) {
        text[position++] = scratch[count - 1 - index];
    }
    if (decimals > 0) {
        text[position++] = '.';
        count = unsigned_digits(fraction, scratch);
        for (int pad = static_cast<int>(count); pad < decimals; pad = pad + 1) {
            text[position++] = '0';
        }
        for (std::size_t index = 0; index < count; index = index + 1) {
            text[position++] = scratch[count - 1 - index];
        }
    }
    text[position] = '\0';
    append(text);
    return *this;
}

LineBuilder& LineBuilder::add_hex(const char* key, const uint8_t* bytes, std::size_t length) {
    static const char DIGITS[] = "0123456789abcdef";
    append(" ");
    append(key);
    append("=");
    for (std::size_t index = 0; index < length; index = index + 1) {
        const char pair[3] = {DIGITS[bytes[index] >> 4], DIGITS[bytes[index] & 0x0f], '\0'};
        append(pair);
    }
    return *this;
}

std::size_t LineBuilder::finish() {
    if (capacity_ == 0) {
        return 0;
    }
    // append() always left room for this.
    out_[length_] = '\n';
    length_ = length_ + 1;
    out_[length_] = '\0';
    return length_;
}

std::size_t format_record(const Record& record, char* out, std::size_t capacity) {
    if (out == nullptr || capacity < 16) {
        return 0;
    }
    switch (record.kind) {
        case RecordKind::TX: {
            LineBuilder line(out, capacity, "tx");
            line.add("t", record.time_us)
                .add_text("plane", plane_text(record.plane))
                .add_unsigned("e", record.epoch)
                .add_unsigned("c", record.counter)
                .add_unsigned("sz", record.frame_bytes)
                .add_unsigned("enc", record.stage_ns[0])
                .add_unsigned("seal", record.stage_ns[1])
                .add_unsigned("link", record.stage_ns[2])
                .add_text("st", radio_session::send_status_name(
                                    static_cast<radio_session::SendStatus>(record.code)));
            return line.finish();
        }
        case RecordKind::RX: {
            LineBuilder line(out, capacity, "rx");
            line.add("t", record.time_us)
                .add_unsigned("e", record.epoch)
                .add_unsigned("c", record.counter)
                .add_unsigned("sz", record.frame_bytes)
                .add_unsigned("topic", record.topic)
                .add_unsigned("g", record.groups)
                .add_unsigned("tus", record.sender_t_us)
                .add_unsigned("open", record.stage_ns[0])
                .add_unsigned("dec", record.stage_ns[1])
                .add_unsigned("val", record.stage_ns[2])
                .add("rssi", record.rssi)
                .add_unsigned("ok", record.flag);
            return line.finish();
        }
        case RecordKind::BEACON: {
            LineBuilder line(out, capacity, "bcn");
            line.add("t", record.time_us)
                .add_unsigned("e", record.epoch)
                .add_unsigned("c", record.counter);
            if (record.code == beacon::KIND_PROJECT_BEACON) {
                line.add_text("kind", "project")
                    .add_text("verdict", beacon::project_beacon_verdict_name(
                                             static_cast<beacon::ProjectBeaconVerdict>(record.detail)));
            } else {
                line.add_text("kind", "status").add_unsigned("flags", record.detail);
            }
            line.add_unsigned("exact", record.flag).add("rssi", record.rssi);
            return line.finish();
        }
        case RecordKind::REJECT: {
            LineBuilder line(out, capacity, "rej");
            line.add("t", record.time_us)
                .add_text("reason", radio_session::reject_reason_name(
                                        static_cast<radio_session::RejectReason>(record.code)))
                .add_unsigned("hdr", record.flag);
            if (record.flag != 0) {
                line.add_text("plane", plane_text(record.plane))
                    .add_unsigned("e", record.epoch)
                    .add_unsigned("c", record.counter);
            }
            line.add_unsigned("sz", record.frame_bytes);
            return line.finish();
        }
        case RecordKind::STALE: {
            LineBuilder line(out, capacity, "stale");
            line.add("t", record.time_us)
                .add_unsigned("group", record.code)
                .add_text("cause", record.detail == 0 ? "expired" : "unknown")
                .add_unsigned("silence_ms", record.span_ms[0])
                .add_unsigned("late_ms", record.span_ms[1]);
            return line.finish();
        }
        case RecordKind::FRESH: {
            LineBuilder line(out, capacity, "fresh");
            line.add("t", record.time_us).add_unsigned("group", record.code);
            return line.finish();
        }
    }
    return 0;
}

}  // namespace bench
}  // namespace obduck
