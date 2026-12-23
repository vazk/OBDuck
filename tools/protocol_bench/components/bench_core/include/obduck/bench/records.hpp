#pragma once

// The bench's line-oriented records.
//
// Every record is one line on the board's USB-Serial-JTAG port, beginning `OBB1 ` and then a
// record type, then `key=value` pairs separated by single spaces. Anything else on the port -
// the ROM's boot banner, ESP-IDF log lines - is not a record and the host tool skips it.
// tools/protocol_bench/bench.py parses exactly this format, and bench_core_test pins it.
//
// Times are microseconds since the board booted, on esp_timer. Stage latencies are
// nanoseconds, from the CPU cycle counter.
//
// A line that does not fit its buffer is never cut silently: it ends after its last whole
// pair, with `truncated=1`.

#include <cstddef>
#include <cstdint>

namespace obduck {
namespace radio_session {
struct Counters;
}

namespace bench {

constexpr const char* RECORD_PREFIX = "OBB1";

// Long enough for any record below; a record that would not fit is cut at a key boundary
// by the formatter, never mid-number, and marked `truncated=1`.
constexpr std::size_t RECORD_LINE_BYTES = 320;

// The longest key a record may carry. The longest the firmware writes is
// `rej_INCOMPATIBLE_MAJOR`, 22 characters. A longer key is refused whole, which cuts the line
// there, rather than written shortened: a shortened key names another field, or none.
constexpr std::size_t MAX_KEY_CHARS = 32;

enum class RecordKind : uint8_t {
    // Role A, one per protected frame handed to the link.
    TX = 0,
    // Role B, one per authenticated RT frame.
    RX = 1,
    // Role B, one per authenticated beacon.
    BEACON = 2,
    // Role B, one per refused frame.
    REJECT = 3,
    // Role B: a telemetry group crossed its max_age_ms with no fresh update.
    STALE = 4,
    // Role B: a stale group was refreshed.
    FRESH = 5
};

// One per-frame event. Fixed size, so it can sit in a ring.
struct Record {
    RecordKind kind = RecordKind::RX;
    int64_t time_us = 0;
    uint16_t epoch = 0;
    uint32_t counter = 0;
    uint16_t frame_bytes = 0;
    uint8_t plane = 0;
    uint8_t topic = 0;
    uint8_t groups = 0;
    // TX: radio_session::SendStatus. REJECT: radio_session::RejectReason. BEACON: the
    // beacon kind. STALE and FRESH: the declared group.
    uint8_t code = 0;
    // RX: every value and age checked out. BEACON: the body is byte-exact with the committed
    // vector's. REJECT: the header parsed.
    uint8_t flag = 0;
    // BEACON: for a ProjectBeacon its verdict, for a StatusBeacon its status flags. STALE:
    // 0 when the group's age ran out, 1 when the sender itself reported it unknown (0xFFFF).
    uint16_t detail = 0;
    uint64_t sender_t_us = 0;
    // TX: encode, seal, link. RX: authenticate and decrypt, decode, validate.
    uint32_t stage_ns[3] = {};
    int32_t rssi = 0;
    // STALE: time since the last telemetry frame, and how late the detection was.
    uint32_t span_ms[2] = {};
};

// Formats one record as a line ending in '\n'. Returns the length written, excluding the
// terminating NUL, or 0 when `capacity` is too small for even the prefix.
std::size_t format_record(const Record& record, char* out, std::size_t capacity);

// A line builder for the records that are not per frame: boot, stat, vec, mb, sweep, scan,
// mode. Appends `key=value` pairs; never writes past `capacity` and always leaves a
// NUL-terminated line.
//
// Each pair goes in whole or not at all. The first pair that does not fit, or whose key is
// longer than MAX_KEY_CHARS, ends the line: nothing after it is added, and finish() appends
// `truncated=1`, for which room is always kept.
class LineBuilder {
public:
    LineBuilder(char* out, std::size_t capacity, const char* type);

    LineBuilder& add(const char* key, int64_t value);
    LineBuilder& add_unsigned(const char* key, uint64_t value);
    LineBuilder& add_text(const char* key, const char* value);
    // Fixed point with `decimals` places, without the printf float path.
    LineBuilder& add_fixed(const char* key, int64_t value, uint32_t scale, int decimals);
    LineBuilder& add_hex(const char* key, const uint8_t* bytes, std::size_t length);

    // Appends `truncated=1` if the line was cut, then '\n', and returns the line length: 0
    // when `capacity` cannot hold even the record type and that mark.
    std::size_t finish();

    bool truncated() const {
        return truncated_;
    }

private:
    bool begin_pair(const char* key);
    void append(const char* text);
    void cut();

    char* out_;
    std::size_t capacity_;
    std::size_t length_ = 0;
    // Where the pair being written began: a pair that does not fit is taken back to here.
    std::size_t pair_start_ = 0;
    bool truncated_ = false;
};

// stat's refusal counters: one `rej_<REASON>=n` per radio_session::RejectReason, in order.
// Their keys are the longest any record carries.
void add_reject_counts(LineBuilder& line, const radio_session::Counters& counters);

}  // namespace bench
}  // namespace obduck
